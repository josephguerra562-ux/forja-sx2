// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 572 in the app, "VU1 a mano", group E: what Battlefield 2: Modern Combat draws its world with. The game keeps a library of routines at the
// start of the VU1's program memory and uploads after it a different part for each kind of object; most parts do the same things in the same
// order, with other options. Known by its microcode's hash.
//
// A run is one strip of up to 56 vertices. Five of the parts are here: one sends each strip twice, a packet with the material and another one
// with the light over it (the same points, the other texture coordinates); another one sends it once; two more, for what shines, send first
// what is around, as seen in the thing (by its normal, or by the reflection), and its own texture over it; and the last one is for the things
// with bones, up to three in each vertex. The game has them in several places of the program memory at the same time (Bodies knows which is
// where). An object's first strip comes through the library's start, 0x0000, with the part's place in ITOP: it brings the object's matrix,
// which is put together with the camera's and the lights' and stays in the registers for the object's other strips, each one a run that starts
// in the middle of the part.
//
// The ground has its own library, much smaller, and its strips are here as well (RunGround).
//
// What stays with microVU: the strips with a triangle to cut (the library's clipper), and the game's other libraries, with their own 0x0000.
//
// Each vertex is four qwords of the input (position, colour, normal and the two pairs of texture coordinates) and four of each packet (texture
// coordinates and Q, colour, fog, and the point with its "don't draw" bit). The PS2 goes through the strip five times (points, light and
// colour, fog, and the second packet, with the results of each one in the packet's memory for the next); here it's one pass, four vertices at a
// time. Every operation is in the program's order, so the results are the same to the bit, those of the vertices that fill the last four too.
// All of the memory is left as microVU does, and of the registers, the ones that some program reads before it writes them: vf1 and vf3-vf12 and
// a few integers are left full of the last vertices.

#include "ForjaVU1ManoShadowComun.h"

#include <atomic>

extern std::atomic<u32> g_forja_vu1_micro_gen; // bumped when VU1 microcode is cleared or reset

namespace
{
	using namespace ForjaShadow;

	// In qwords. The memory is two halves of 512: the inputs come to the start of either, and the packets go to the end of both.
	constexpr u32 kHalf = 0x200, kHeader = 0x23, kObject = 0x24, kMaterial = 0x2c, kPacket = 0x10c;
	constexpr u32 kMost = 56; // vertices, by fours: what fits between the header and the packet

	// The strip's header, x: its vertices in the low byte, and these; y: where they are, and these.
	constexpr u32 kBlendFirst = 0x100, kBlendSecond = 0x200, kLit = 0x400, kLast = 0x800, kFirstTurned = 0x1000, kTwoSided = 0x2000;
	constexpr u32 kOwnAlpha = 0x100; // of the part with one packet
	constexpr u32 kTagA = 0x1000000e; // a GIF tag of registers with their addresses, as the program writes it

	FORJA_HOT __m128 Q(const u8* p, u32 qw) { return _mm_load_ps(reinterpret_cast<const float*>(p + qw * 16)); }
	FORJA_HOT void P(u8* p, u32 qw, __m128 v) { _mm_store_ps(reinterpret_cast<float*>(p + qw * 16), v); }
	FORJA_HOT u32 Word(const u8* mem, u32 qw, u32 lane)
	{
		u32 v;
		std::memcpy(&v, mem + (qw & 0x3ff) * 16 + lane * 4, 4);
		return v;
	}
	template <int L>
	FORJA_HOT void StoreLane(u8* p, u32 qw, u32 lane, __m128 v)
	{
		const int x = _mm_extract_ps(v, L);
		std::memcpy(p + qw * 16 + lane * 4, &x, 4);
	}
	FORJA_HOT void Turn(__m128& a, __m128& b, __m128& c, __m128& d)
	{
		const __m128 t0 = _mm_unpacklo_ps(a, b), t1 = _mm_unpackhi_ps(a, b), t2 = _mm_unpacklo_ps(c, d), t3 = _mm_unpackhi_ps(c, d);
		a = _mm_movelh_ps(t0, t2);
		b = _mm_movehl_ps(t2, t0);
		c = _mm_movelh_ps(t1, t3);
		d = _mm_movehl_ps(t3, t1);
	}
	// MAX and MINI of anything with a number that isn't negative (MINI: of two, one of them at least): the bits as integers.
	FORJA_HOT __m128 MaxP(__m128 v, __m128 positive) { return AsF(_mm_max_epi32(AsI(v), AsI(positive))); }
	FORJA_HOT __m128 MinP(__m128 v, __m128 positive) { return AsF(_mm_min_epi32(AsI(v), AsI(positive))); }
	FORJA_HOT __m128 One() { return _mm_set1_ps(1.0f); }
	// 1 / v: by zero (or a denormal) SSE gives an infinity, and the VU1 the biggest number, with the sign. A NaN goes through (the second operand).
	FORJA_HOT __m128 Inverse(__m128 v) { return _mm_max_ps(Bits(k_min), _mm_min_ps(Bits(k_max), _mm_div_ps(One(), v))); }

	FORJA_HOT __m128 Ints(u32 x, u32 y, u32 z, u32 w) { return AsF(_mm_setr_epi32(static_cast<int>(x), static_cast<int>(y), static_cast<int>(z), static_cast<int>(w))); }

	// What an object's strips share, from the registers: each number in four lanes. No NaNs in them (Load looks), so that their products and
	// sums may be written in either order; the ones of two of the strip's own numbers go through AddO and MulO.
	struct alignas(16) Numbers
	{
		__m128 m[4][4]; // vf16-vf19, the matrix: [column][x y z w]
		__m128 move; // the header's w: positions come as big floats with a power of two added
		__m128 fade_by, fade_from; // vf15: the alpha, by w
		__m128 fog_by, fog_from, fog_least, fog_most; // vf27
		__m128 turn[3][3]; // vf24-vf26: the normal to the lights
		__m128 light[4][3]; // vf28-vf31: their colours, and the ambient's
		__m128 outer_by[2], outer_from[3], inner_by[2], inner_from[3]; // vf20-vf23: two boxes, by w: out of the first one nothing is seen, inside the second one nothing has to be cut
		__m128 nearest; // half of the first one's near distance: w is never less, to divide
	};
	template <int N>
	FORJA_HOT void Splat(__m128 (&to)[N], __m128 v)
	{
		to[0] = All<0>(v);
		to[1] = All<1>(v);
		if constexpr (N > 2)
			to[2] = All<2>(v);
		if constexpr (N > 3)
			to[3] = All<3>(v);
	}
	// False: some number is a NaN, or the fog's aren't from 0 to a million.
	FORJA_HOT bool Load(Numbers& k, const VECTOR* vf, __m128 header, bool lit, bool may_cross)
	{
		const __m128 xyz = Bits(k_xyz), fade = _mm_blend_ps(Reg(vf[15]), _mm_setzero_ps(), 4), fog = Reg(vf[27]);
		__m128 nan = _mm_cmpunord_ps(All<3>(header), fog);
		nan = _mm_or_ps(nan, _mm_cmpunord_ps(Reg(vf[16]), Reg(vf[17])));
		nan = _mm_or_ps(nan, _mm_cmpunord_ps(Reg(vf[18]), Reg(vf[19])));
		nan = _mm_or_ps(nan, _mm_cmpunord_ps(fade, fade));
		for (u32 c = 0; c < 4; c++)
			Splat(k.m[c], Reg(vf[16 + c]));
		k.move = _mm_add_ps(_mm_setzero_ps(), All<3>(header));
		const __m128 full = lit ? _mm_add_ps(One(), All<3>(fade)) : One();
		k.fade_by = All<0>(fade);
		k.fade_from = _mm_mul_ps(full, All<1>(fade));
		k.fog_by = All<3>(fog);
		k.fog_from = _mm_mul_ps(One(), All<2>(fog));
		k.fog_least = All<0>(fog);
		k.fog_most = All<1>(fog);
		if (lit)
		{
			__m128 bad = _mm_setzero_ps();
			for (u32 c = 0; c < 3; c++)
			{
				Splat(k.turn[c], Reg(vf[24 + c]));
				bad = _mm_or_ps(bad, _mm_cmpunord_ps(Reg(vf[24 + c]), Reg(vf[28 + c])));
			}
			for (u32 c = 0; c < 4; c++)
				Splat(k.light[c], Reg(vf[28 + c]));
			bad = _mm_or_ps(bad, _mm_cmpunord_ps(Reg(vf[31]), Reg(vf[31])));
			nan = _mm_or_ps(nan, _mm_and_ps(bad, xyz));
		}
		if (may_cross)
		{
			__m128 bad = _mm_or_ps(_mm_cmpunord_ps(Reg(vf[21]), Reg(vf[23])), _mm_movelh_ps(_mm_cmpunord_ps(Reg(vf[20]), Reg(vf[22])), _mm_setzero_ps()));
			nan = _mm_or_ps(nan, _mm_and_ps(bad, xyz));
			Splat(k.outer_by, Reg(vf[20]));
			Splat(k.outer_from, Reg(vf[21]));
			Splat(k.inner_by, Reg(vf[22]));
			Splat(k.inner_from, Reg(vf[23]));
			k.nearest = _mm_mul_ps(MaxP(k.outer_from[2], _mm_setzero_ps()), _mm_set1_ps(0.5f));
			// A denormal, as zero: they're compared as they are. MulO, because the compiler takes away an intrinsic's product by 1.
			k.outer_from[2] = MulO(k.outer_from[2], One());
			k.inner_from[2] = MulO(k.inner_from[2], One());
		}
		return (_mm_movemask_ps(nan) | (_mm_movemask_ps(fog) & 3)) == 0 && LaneU(k.fog_most) < 0x49800000;
	}

	struct Points
	{
		__m128 x, y, z, w;
	};
	// Four positions of the input (p: the first one).
	struct Places
	{
		__m128 x, y, z;
	};
	FORJA_HOT Places LoadPlaces(const Numbers& k, const u8* p)
	{
		const __m128 a = Q(p, 0), b = Q(p, 4), c = Q(p, 8), d = Q(p, 12);
		const __m128 t0 = _mm_unpacklo_ps(a, b), t1 = _mm_unpackhi_ps(a, b), t2 = _mm_unpacklo_ps(c, d), t3 = _mm_unpackhi_ps(c, d);
		return {_mm_add_ps(_mm_movelh_ps(t0, t2), k.move), _mm_add_ps(_mm_movehl_ps(t2, t0), k.move), _mm_add_ps(_mm_movelh_ps(t1, t3), k.move)};
	}
	FORJA_HOT Points ByMatrix(const Numbers& k, const Places& p)
	{
		const auto row = [&](u32 r) {
			return _mm_add_ps(k.m[3][r], AddO(AddO(_mm_mul_ps(p.x, k.m[0][r]), _mm_mul_ps(p.y, k.m[1][r])), _mm_mul_ps(p.z, k.m[2][r])));
		};
		return {row(0), row(1), row(2), row(3)};
	}
	FORJA_HOT Points Transform(const Numbers& k, const u8* p) { return ByMatrix(k, LoadPlaces(k, p)); }

	// The strips whose object may cross the screen's edges, before anything is written: every point, and what the two boxes say.
	struct Crossing
	{
		Points at[kMost / 4 + 1]; // and the first one after them
		u64 cut; // a bit for each vertex: its triangle crosses the inner box
		u64 marked; // the clipper has it
	};
	FORJA_HOT void Look(const Numbers& k, Crossing& c, const u8* in, u32 whole, const u8* after)
	{
		const __m128 sign = Bits(k_sign);
		// Which side of each of a box's planes, but the far one: x y and z against w, at least the nearest.
		struct Side
		{
			u64 x0, x1, y0, y1, z;
		};
		Side o{};
		u64 in_out = 0;
		const auto side = [&](const Points& p, const __m128 (&by)[2], const __m128 (&from)[3], u32 (&bit)[5]) {
			const __m128 w = MaxP(p.w, k.nearest);
			const __m128 x = AddO(_mm_mul_ps(p.w, from[0]), _mm_mul_ps(p.x, by[0])), y = AddO(_mm_mul_ps(p.w, from[1]), _mm_mul_ps(p.y, by[1]));
			const auto more = [&](__m128 v) { return static_cast<u32>(_mm_movemask_ps(AsF(_mm_cmpgt_epi32(AsI(v), AsI(w))))); };
			bit[0] = more(x);
			bit[1] = more(_mm_xor_ps(x, sign));
			bit[2] = more(y);
			bit[3] = more(_mm_xor_ps(y, sign));
			bit[4] = more(from[2]);
		};
		for (u32 g = 0; g <= whole / 4; g++)
		{
			c.at[g] = Transform(k, g == whole / 4 ? after : in + g * 256);
			u32 a[5], b[5];
			side(c.at[g], k.outer_by, k.outer_from, a);
			side(c.at[g], k.inner_by, k.inner_from, b);
			const u32 s = g * 4;
			o.x0 |= static_cast<u64>(a[0]) << s;
			o.x1 |= static_cast<u64>(a[1]) << s;
			o.y0 |= static_cast<u64>(a[2]) << s;
			o.y1 |= static_cast<u64>(a[3]) << s;
			o.z |= static_cast<u64>(a[4]) << s;
			in_out |= static_cast<u64>(b[0] | b[1] | b[2] | b[3] | b[4]) << s;
		}
		// A triangle is out if its three corners are out of the same plane. The first two have none, and count as out.
		const auto three = [](u64 v) { return v & (v << 1 | 1) & (v << 2 | 3); };
		const u64 out = three(o.x0) | three(o.x1) | three(o.y0) | three(o.y1) | three(o.z);
		// The inner box, of any of the three; the clip flag still has the outer one's of the last two points when the strip starts.
		const u64 any = o.x0 | o.x1 | o.y0 | o.y1 | o.z, last = any >> whole & 1, before = any >> (whole - 1) & 1;
		c.cut = in_out | (in_out << 1) | (in_out << 2) | last | before | last << 1;
		u64 hidden = 0;
		for (u32 i = 0; i < whole; i++)
			hidden |= static_cast<u64>(in[i * 64 + 16] & 1) << i;
		c.marked = c.cut & ~out & ~hidden & ((1ull << whole) - 1);
	}

	// Texture coordinates of a vertex, the two pairs, from 20.12 integers.
	FORJA_HOT __m128 Texture(const u8* v) { return _mm_mul_ps(_mm_cvtepi32_ps(_mm_load_si128(reinterpret_cast<const __m128i*>(v + 48))), _mm_set1_ps(0.000244140625f)); }

	// From here, Two: with the second packet (b); if not, b isn't used.
	// Vertex J of the four: its texture coordinates by Q to the packets. The qword's last lane is what was there, or w.
	template <int J, bool Cross, bool Two>
	FORJA_HOT void PutTexture(const u8* v, u8* a, u8* b, __m128 q, __m128 w)
	{
		const __m128 each = All<J>(q), st = _mm_mul_ps(Texture(v + J * 64), each);
		const __m128 rest = Cross ? _mm_insert_ps(each, w, J << 6 | 3 << 4) : _mm_insert_ps(each, _mm_load_ss(reinterpret_cast<const float*>(a + J * 64 + 12)), 3 << 4);
		P(a, J * 4, _mm_shuffle_ps(st, rest, 0xe4));
		if constexpr (Two)
			P(b, J * 4, _mm_shuffle_ps(st, rest, 0xee));
	}
	// v with its w from b's lane J. In assembler because the compiler makes two instructions of the intrinsic.
	template <int J>
	FORJA_HOT __m128 WithW(__m128 v, __m128 b)
	{
		__m128 r;
		__asm__("vinsertps %3, %2, %1, %0" : "=x"(r) : "x"(v), "x"(b), "i"(J << 6 | 3 << 4));
		return r;
	}
	template <int J, bool Two>
	FORJA_HOT void PutColour(u8* a, u8* b, __m128 colour, __m128 alpha)
	{
		P(a, J * 4 + 1, WithW<J>(colour, alpha));
		if constexpr (Two)
			P(b, J * 4 + 1, _mm_blend_ps(colour, AsF(_mm_set1_epi32(0x80)), 8));
	}

	// Four vertices being done, the ones that aren't in the packets yet.
	struct Four
	{
		Points at;
		__m128 q; // 1 / w
	};
	template <bool Cross>
	FORJA_HOT Four Start(const Numbers& k, const u8* v, const Points* at)
	{
		Four f;
		f.at = Cross ? *at : Transform(k, v);
		f.q = Inverse(Cross ? MaxP(f.at.w, k.nearest) : f.at.w);
		return f;
	}

	// The four's points to the packets. cut: a bit for each one whose triangle crosses an edge.
	template <bool Cross, bool Two>
	FORJA_HOT void PutPoints(const Four& f, const u8* v, u8* a, u8* b, u32 cut)
	{
		const auto of = [v](u32 j) { return static_cast<int>(Word(v, j * 4 + 1, 0)); };
		// The colour's red has in its low bit that the triangle the vertex ends isn't drawn.
		const __m128i red = _mm_setr_epi32(of(0), of(1), of(2), of(3));
		const __m128i hidden = _mm_and_si128(red, _mm_set1_epi32(1));
		__m128i skip;
		if constexpr (Cross)
		{
			const __m128i each = _mm_setr_epi32(1, 2, 4, 8);
			const __m128i crosses = _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(static_cast<int>(cut)), each), each);
			skip = _mm_and_si128(_mm_or_si128(_mm_cmpgt_epi32(hidden, _mm_setzero_si128()), crosses), _mm_set1_epi32(0xffff));
		}
		else
			skip = _mm_add_epi32(hidden, _mm_set1_epi32(0x7fff));
		__m128 x = Ftoi4(MulO(f.at.x, f.q)), y = Ftoi4(MulO(f.at.y, f.q)), z = Ftoi4(MulO(f.at.z, f.q)), s = AsF(skip);
		Turn(x, y, z, s);
		P(a, 3, x);
		P(a, 7, y);
		P(a, 11, z);
		P(a, 15, s);
		if constexpr (Two)
		{
			P(b, 3, x);
			P(b, 7, y);
			P(b, 11, z);
			P(b, 15, s);
		}
	}

	// Four normals.
	struct Normals
	{
		__m128 x, y, z;
	};
	FORJA_HOT Normals LoadNormals(const u8* v)
	{
		__m128 x = Q(v, 2), y = Q(v, 6), z = Q(v, 10), w = Q(v, 14);
		Turn(x, y, z, w);
		return {Itof0(x), Itof0(y), Itof0(z)};
	}

	// Four colours with the light: red, green and blue. Size: a vertex's, in qwords.
	template <u32 Size>
	FORJA_HOT void Shade(const Numbers& k, const Normals& n, const u8* v, __m128 (&c)[4])
	{
		const auto facing = [&](u32 r) {
			const __m128 d = AddO(_mm_mul_ps(n.z, k.turn[2][r]), AddO(_mm_mul_ps(n.x, k.turn[0][r]), _mm_mul_ps(n.y, k.turn[1][r])));
			return MaxP(d, _mm_setzero_ps());
		};
		const __m128 lx = facing(0), ly = facing(1), lz = facing(2);
		const auto shade = [&](u32 r, __m128 colour) {
			const __m128 l = _mm_add_ps(k.light[3][r], AddO(AddO(_mm_mul_ps(lx, k.light[0][r]), _mm_mul_ps(ly, k.light[1][r])), _mm_mul_ps(lz, k.light[2][r])));
			return AsF(_mm_cvttps_epi32(MinP(MaxP(MulO(Itof0(colour), l), _mm_setzero_ps()), _mm_set1_ps(255.0f))));
		};
		__m128 cr = Q(v, 1), cg = Q(v, Size + 1), cb = Q(v, 2 * Size + 1), ca = Q(v, 3 * Size + 1);
		Turn(cr, cg, cb, ca);
		c[0] = shade(0, cr);
		c[1] = shade(1, cg);
		c[2] = shade(2, cb);
	}

	// The alpha, between 1 and 128, and the colour, with the light if the strip has it. second(j): what has, in w, the second packet's alpha.
	template <bool Lit, bool Two, typename Second>
	FORJA_HOT void PutColours(const Numbers& k, const __m128 w, const u8* v, const Normals* normals, u8* a, u8* b, const Second& second)
	{
		const __m128 fade = MinP(_mm_add_ps(k.fade_from, _mm_mul_ps(w, k.fade_by)), One());
		const __m128 alpha = AsF(_mm_cvttps_epi32(MaxP(_mm_mul_ps(fade, _mm_set1_ps(128.0f)), One())));
		if constexpr (Lit)
		{
			__m128 c[4];
			Shade<4>(k, *normals, v, c);
			c[3] = alpha;
			Turn(c[0], c[1], c[2], c[3]);
			for (u32 j = 0; j < 4; j++)
			{
				P(a, j * 4 + 1, c[j]);
				if constexpr (Two)
					P(b, j * 4 + 1, _mm_blend_ps(c[j], second(j), 8));
			}
		}
		else
		{
			const auto colour = [v](u32 j) { return MinP(MaxP(Q(v, j * 4 + 1), _mm_setzero_ps()), AsF(_mm_set1_epi32(255))); };
			PutColour<0, Two>(a, b, colour(0), alpha);
			PutColour<1, Two>(a, b, colour(1), alpha);
			PutColour<2, Two>(a, b, colour(2), alpha);
			PutColour<3, Two>(a, b, colour(3), alpha);
		}
	}
	// The fog's, in the last lane of the qword that has the first three w's in the first vertex, and what was there in the others.
	template <bool Two>
	FORJA_HOT void PutFog(const Numbers& k, const __m128 w, u8* a, u8* b)
	{
		const __m128 near_fog = MinP(MaxP(_mm_add_ps(k.fog_from, _mm_mul_ps(w, k.fog_by)), k.fog_least), k.fog_most);
		const __m128 fog = AsF(_mm_cvttps_epi32(_mm_mul_ps(near_fog, _mm_set1_ps(16.0f))));
		P(a, 2, _mm_insert_ps(_mm_add_ps(w, _mm_setzero_ps()), fog, 0 << 6 | 3 << 4)); // the sum: -0 is left as 0
		StoreLane<1>(a, 6, 3, fog);
		StoreLane<2>(a, 10, 3, fog);
		StoreLane<3>(a, 14, 3, fog);
		if constexpr (Two)
		{
			StoreLane<0>(b, 2, 3, fog);
			StoreLane<1>(b, 6, 3, fog);
			StoreLane<2>(b, 10, 3, fog);
			StoreLane<3>(b, 14, 3, fog);
		}
	}

	// The rest of them: v, the input; a and b, the packets.
	template <bool Lit, bool Cross, bool Two>
	FORJA_HOT void PutRest(const Numbers& k, const __m128 w, const __m128 q, const u8* v, u8* a, u8* b)
	{
		PutTexture<0, Cross, Two>(v, a, b, q, w);
		PutTexture<1, Cross, Two>(v, a, b, q, w);
		PutTexture<2, Cross, Two>(v, a, b, q, w);
		PutTexture<3, Cross, Two>(v, a, b, q, w);
		const auto opaque = [](u32) { return AsF(_mm_set1_epi32(0x80)); };
		if constexpr (Lit)
		{
			const Normals n = LoadNormals(v);
			PutColours<true, Two>(k, w, v, &n, a, b, opaque);
		}
		else
			PutColours<false, Two>(k, w, v, nullptr, a, b, opaque);
		PutFog<Two>(k, w, a, b);
	}

	// A strip: in, a and b are its first vertex in the input and in the packets; whole, its vertices by fours.
	template <bool Lit, bool Cross, bool Two>
	__attribute__((noinline)) void Draw(const Numbers& k, const u8* in, u8* a, u8* b, u32 n, u32 whole, const Crossing* c)
	{
		// The second packet isn't filled by fours: what is after its last vertex stays.
		__m128 kept[12];
		const u32 more = Two ? (whole - n) * 4 : 0;
		u8* const b_end = b + n * 64;
		for (u32 i = 0; i < more; i++)
			kept[i] = Q(b_end, i);
		// The next four are started in the middle of each four, so that the division (the longest wait) goes along with the rest of it.
		const Points* at = Cross ? c->at : nullptr;
		u64 cut = Cross ? c->cut : 0;
		Four f = Start<Cross>(k, in, at);
		for (const u8* const end = in + whole * 64; in != end; in += 256, a += 256, b += 256, cut >>= 4)
		{
			const Four next = Start<Cross>(k, in + 256, Cross ? ++at : nullptr);
			PutPoints<Cross, Two>(f, in, a, b, static_cast<u32>(cut) & 15);
			PutRest<Lit, Cross, Two>(k, f.at.w, f.q, in, a, b);
			f = next;
		}
		for (u32 i = 0; i < more; i++)
			P(b_end, i, kept[i]);
		// The first one is with the start of a vertex after them.
		if constexpr (Cross)
		{
			StoreLane<0>(a, 0, 3, f.at.w);
			Turn(f.at.x, f.at.y, f.at.z, f.at.w);
			P(a, 3, f.at.x);
		}
		else
		{
			const __m128 q = All<0>(f.q);
			P(a, 0, _mm_blend_ps(_mm_blend_ps(_mm_mul_ps(Texture(in), q), q, 4), Q(a, 0), 8));
		}
	}

	// The shiny things: the first packet's texture is what is around, by where the eye would see it: Dome, by the normal as seen from the eye;
	// if not, by the reflection, in a picture of a ball. The second packet has the thing's own texture.
	struct alignas(16) Shine
	{
		__m128 to[4][3]; // the object's matrix alone: [column][x y z]
		__m128 eye[3], up[3];
		__m128 alpha; // the second packet's, in w
		bool own; // it's the vertex's
	};
	// False: some number is a NaN or an infinity.
	FORJA_HOT bool LoadShine(Shine& k, const u8* mem, u32 matrix)
	{
		__m128 nan = _mm_setzero_ps();
		const auto take = [&](__m128 (&to)[3], u32 qw) {
			const __m128 v = Ld(mem, qw);
			const __m128 nothing = _mm_sub_ps(v, v); // but of an infinity
			nan = _mm_or_ps(nan, _mm_cmpunord_ps(nothing, nothing));
			Splat(to, v);
		};
		for (u32 c = 0; c < 4; c++)
			take(k.to[c], matrix + c);
		take(k.eye, 506);
		take(k.up, 504);
		const __m128 alpha = _mm_add_ps(Ld(mem, 502), _mm_setzero_ps());
		k.own = (_mm_movemask_ps(alpha) & 8) != 0;
		k.alpha = Ftoi0(alpha);
		return (_mm_movemask_ps(nan) & 7) == 0;
	}
	// 1 / sqrt(v).
	FORJA_HOT __m128 InverseRoot(__m128 v) { return Inverse(_mm_sqrt_ps(_mm_and_ps(v, Bits(k_abs)))); }
	// Four vertices' coordinates in the picture, 0 to 1.
	template <bool Dome>
	FORJA_HOT void Reflect(const Shine& k, const Places& p, const Normals& n, __m128& s, __m128& t)
	{
		const __m128 part = _mm_set1_ps(0.015625f), half = _mm_set1_ps(0.5f);
		const __m128 nx = _mm_mul_ps(n.x, part), ny = _mm_mul_ps(n.y, part), nz = _mm_mul_ps(n.z, part);
		const auto normal = [&](u32 r) {
			return _mm_add_ps(_mm_mul_ps(k.to[2][r], nz), _mm_add_ps(_mm_mul_ps(k.to[0][r], nx), _mm_mul_ps(k.to[1][r], ny)));
		};
		const auto from_eye = [&](u32 r) {
			const __m128 at = AddO(AddO(_mm_mul_ps(k.to[0][r], p.x), _mm_mul_ps(k.to[1][r], p.y)), _mm_mul_ps(k.to[2][r], p.z));
			return _mm_sub_ps(_mm_add_ps(at, _mm_mul_ps(k.to[3][r], One())), k.eye[r]);
		};
		const auto dot = [](__m128 ax, __m128 ay, __m128 az, __m128 bx, __m128 by, __m128 bz) {
			return AddO(AddO(MulO(ax, bx), MulO(ay, by)), MulO(az, bz));
		};
		const __m128 ex = from_eye(0), ey = from_eye(1), ez = from_eye(2), wx = normal(0), wy = normal(1), wz = normal(2);
		const __m128 near = InverseRoot(dot(ex, ey, ez, ex, ey, ez));
		const __m128 dx = MulO(ex, near), dy = MulO(ey, near), dz = MulO(ez, near);
		if constexpr (Dome)
		{
			// The eye's right and up.
			const __m128 rx = _mm_sub_ps(_mm_mul_ps(k.up[1], dz), _mm_mul_ps(dy, k.up[2]));
			const __m128 ry = _mm_sub_ps(_mm_mul_ps(k.up[2], dx), _mm_mul_ps(dz, k.up[0]));
			const __m128 rz = _mm_sub_ps(_mm_mul_ps(k.up[0], dy), _mm_mul_ps(dx, k.up[1]));
			const __m128 ux = _mm_sub_ps(MulO(ry, dz), MulO(dy, rz));
			const __m128 uy = _mm_sub_ps(MulO(rz, dx), MulO(dz, rx));
			const __m128 uz = _mm_sub_ps(MulO(rx, dy), MulO(dx, ry));
			s = AddO(_mm_mul_ps(rz, wz), AddO(_mm_mul_ps(rx, wx), _mm_mul_ps(ry, wy)));
			t = AddO(_mm_mul_ps(uz, wz), AddO(_mm_mul_ps(ux, wx), _mm_mul_ps(uy, wy)));
		}
		else
		{
			const __m128 towards = dot(dx, dy, dz, wx, wy, wz);
			const auto turned = [&](__m128 d, __m128 w) {
				const __m128 v = _mm_mul_ps(w, towards);
				return _mm_sub_ps(d, _mm_add_ps(v, v));
			};
			const __m128 mx = turned(dx, wx), my = _mm_mul_ps(_mm_add_ps(turned(dy, wy), One()), half), mz = turned(dz, wz);
			const __m128 size = InverseRoot(dot(mx, my, mz, mx, my, mz));
			const __m128 x = MulO(mx, size), y = MulO(my, size), z = MulO(mz, size);
			// By (1, 0, 0) and (0, 0, -1): the zeros only matter to what isn't a number.
			const __m128 no = _mm_setzero_ps(), y0 = _mm_mul_ps(y, no);
			s = AddO(_mm_mul_ps(z, no), AddO(x, y0));
			t = AddO(MulO(z, _mm_set1_ps(-1.0f)), AddO(_mm_mul_ps(x, no), y0));
		}
		s = _mm_mul_ps(_mm_add_ps(s, One()), half);
		t = _mm_mul_ps(_mm_add_ps(t, One()), half);
	}

	// A strip of them, as Draw. slid: what the clipping's look adds to the own texture's coordinates.
	template <bool Dome, bool Cross>
	__attribute__((noinline)) void DrawShiny(const Numbers& k, const Shine& shine, const u8* in, u8* a, u8* b, u32 n, u32 whole, u8* after, bool over, const Crossing* c, __m128 slid)
	{
		const u8* const first = in;
		u8* const first_a = a;
		__m128 kept[12];
		const u32 more = (whole - n) * 4;
		u8* const b_end = b + n * 64;
		for (u32 i = 0; i < more; i++)
			kept[i] = Q(b_end, i);
		const Points* at = Cross ? c->at : nullptr;
		u64 cut = Cross ? c->cut : 0;
		Four f = Start<Cross>(k, in, at);
		if (!Cross && over) // it had left there the first ones' w, for the alpha
			P(after, 3, _mm_add_ps(f.at.w, _mm_setzero_ps()));
		for (const u8* const end = in + whole * 64; in != end; in += 256, a += 256, b += 256, cut >>= 4)
		{
			const Four next = Start<Cross>(k, in + 256 == end ? after : in + 256, Cross ? ++at : nullptr);
			PutPoints<Cross, true>(f, in, a, b, static_cast<u32>(cut) & 15);
			const Normals normals = LoadNormals(in);
			__m128 s, t;
			Reflect<Dome>(shine, LoadPlaces(k, in), normals, s, t);
			s = MulO(s, f.q);
			t = MulO(t, f.q);
			const __m128 st[2] = {_mm_unpacklo_ps(s, t), _mm_unpackhi_ps(s, t)};
			const auto texture = [&]<int J>() {
				const __m128 each = All<J>(f.q);
				const __m128 rest = Cross ? _mm_insert_ps(each, f.at.w, J << 6 | 3 << 4) : _mm_insert_ps(each, _mm_load_ss(reinterpret_cast<const float*>(a + J * 64 + 12)), 3 << 4);
				P(a, J * 4, _mm_shuffle_ps(st[J >> 1], rest, J & 1 ? 0xee : 0xe4));
				const __m128 own = _mm_mul_ps(_mm_mul_ps(Itof0(Q(in, J * 4 + 3)), _mm_set1_ps(0.00390625f)), each);
				P(b, J * 4, _mm_blend_ps(own, rest, 12));
			};
			texture.template operator()<0>();
			texture.template operator()<1>();
			texture.template operator()<2>();
			texture.template operator()<3>();
			PutColours<true, true>(k, f.at.w, in, &normals, a, b, [&](u32 j) { return shine.own ? Q(in, j * 4 + 1) : shine.alpha; });
			PutFog<true>(k, f.at.w, a, b);
			f = next;
		}
		for (u32 i = 0; i < more; i++)
			P(b_end, i, kept[i]);
		// The first packet's vertices after the last one have their own texture.
		for (u32 i = n; i < whole; i++)
		{
			const __m128 old = Q(first_a, i * 4), own = Texture(first + i * 64);
			P(first_a, i * 4, _mm_blend_ps(MulO(Cross ? AddO(own, slid) : own, All<2>(old)), old, 12));
		}
		if constexpr (Cross)
		{
			StoreLane<0>(a, 0, 3, f.at.w);
			Turn(f.at.x, f.at.y, f.at.z, f.at.w);
			P(a, 3, f.at.x);
		}
		else
		{
			const __m128 q = All<0>(f.q);
			P(a, 0, _mm_blend_ps(_mm_blend_ps(_mm_mul_ps(Texture(after), q), q, 4), Q(a, 0), 8));
		}
	}

	// The texture coordinates moved by the object's (the qword 4 of the memory), in the input itself.
	__attribute__((noinline)) void MoveTexture(u8* in, u32 n, __m128 by)
	{
		const __m128 last = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), part = _mm_mul_ps(by, One());
		for (u32 i = 0; i < n; i++)
		{
			const __m128 v = _mm_mul_ps(Itof0(Q(in, i * 4 + 3)), _mm_set1_ps(0.00390625f));
			P(in, i * 4 + 3, Ftoi0(_mm_add_ps(last, _mm_mul_ps(AddO(part, v), _mm_set1_ps(256.0f)))));
		}
	}

	// The part with one packet, with the vertices' own alpha instead of 128 for all: it's put after the rest.
	__attribute__((noinline)) void OwnAlpha(const Numbers& k, const u8* in, u8* a, u32 whole)
	{
		for (u32 i = 0; i < whole; i += 4, in += 256, a += 256)
		{
			const __m128 fade = MinP(MaxP(_mm_add_ps(k.fade_from, _mm_mul_ps(Transform(k, in).w, k.fade_by)), _mm_setzero_ps()), One());
			const __m128 own = MulO(Itof0(Ints(Word(in, 1, 3), Word(in, 5, 3), Word(in, 9, 3), Word(in, 13, 3))), fade);
			const __m128 alpha = AsF(_mm_cvttps_epi32(MinP(MaxP(own, One()), _mm_set1_ps(255.0f))));
			StoreLane<0>(a, 1, 3, alpha);
			StoreLane<1>(a, 5, 3, alpha);
			StoreLane<2>(a, 9, 3, alpha);
			StoreLane<3>(a, 13, 3, alpha);
		}
	}

	// a x b, as the VU1 does it.
	FORJA_HOT __m128 Cross3(__m128 a, __m128 b)
	{
		const auto yzx = [](__m128 v) { return _mm_shuffle_ps(v, v, 0xc9); };
		const auto zxy = [](__m128 v) { return _mm_shuffle_ps(v, v, 0xd2); };
		return _mm_sub_ps(MulO(yzx(a), zxy(b)), MulO(yzx(b), zxy(a)));
	}
	// Strips seen from both sides: the normals of the triangles that show their back are turned round, in the input itself. m: the matrix, vf16
	// to vf19; in: the first vertex; turned: the strip's first triangle is the other way. Returns the PS2's cycles.
	__attribute__((noinline)) u32 TurnNormals(const VECTOR* m, __m128 move, u8* in, u32 n, bool turned)
	{
		// Where it's seen from: the point the matrix takes to x = y = w = 0, by the inverse of those three rows.
		const auto xyw = [](const VECTOR& v) { return _mm_shuffle_ps(Reg(v), Reg(v), 0xf4); };
		const __m128 c0 = xyw(m[0]), c1 = xyw(m[1]), c2 = xyw(m[2]);
		__m128 r0 = Cross3(c1, c2);
		__m128 r1 = Cross3(c2, c0);
		__m128 r2 = Cross3(c0, c1);
		const __m128 parts = MulO(r0, c0), whole = AddO(AddO(All<0>(parts), All<1>(parts)), All<2>(parts));
		const __m128 q = Inverse(whole), to = _mm_sub_ps(_mm_setzero_ps(), xyw(m[3]));
		r0 = MulO(MulO(r0, q), to);
		r1 = MulO(MulO(r1, q), to);
		r2 = MulO(MulO(r2, q), to);
		const __m128 ex = AddO(AddO(All<0>(r0), All<1>(r0)), All<2>(r0));
		const __m128 ey = AddO(AddO(All<1>(r1), All<0>(r1)), All<2>(r1));
		const __m128 ez = AddO(AddO(All<2>(r2), All<0>(r2)), All<1>(r2));
		const __m128 eye = _mm_movelh_ps(_mm_unpacklo_ps(ex, ey), ez);

		const auto negate = [in](u32 i) {
			const __m128 v = Q(in, i * 4 + 2);
			P(in, i * 4 + 2, _mm_blend_ps(Ftoi0(_mm_sub_ps(_mm_setzero_ps(), Itof0(v))), v, 8));
		};
		const auto hidden = [in](u32 i) { return (in[(i * 4 + 1) * 16] & 1) != 0; };
		u32 cycles = 54 + 13 * (n - 2);
		bool back = turned;
		for (u32 i = 2; i < n; i++)
		{
			if (hidden(i))
			{
				back = turned;
				continue;
			}
			cycles += 37;
			const __m128 p0 = AddO(Q(in, i * 4 - 8), move), p1 = AddO(Q(in, i * 4 - 4), move), p2 = AddO(Q(in, i * 4), move);
			const __m128 d = MulO(Cross3(_mm_sub_ps(p0, p1), _mm_sub_ps(p2, p1)), _mm_sub_ps(eye, p0));
			if (((LaneU(AddO(AddO(d, All<1>(d)), All<2>(d))) >> 31) != 0) == back)
			{
				cycles += 22;
				if (hidden(i - 1)) // the first one of its own: the other two vertices also
				{
					cycles += 2;
					negate(i - 2);
					negate(i - 1);
				}
				negate(i);
			}
			turned = false;
			back = !back;
		}
		return cycles;
	}

	// What an object's first strip leaves in the registers for the others, and in the memory; done apart, for the runs that are left to microVU.
	struct Object
	{
		VECTOR vf[32]; // vf15-vf31
		u32 alpha, fog; // of the object's place, for the CPU's side
		bool blend; // some of it is so far that it fades
		u32 lights; // where the ones of the object's place are
	};
	// object: its matrix (4), a box that has it all in (2), and its options (2).
	__attribute__((noinline)) void Prepare(Object& o, const VURegs& vu, const u8* mem, u32 object)
	{
		const auto at = [mem](u32 qw) { return Ld(mem, qw); };
		const __m128 options = at(object + 6);
		const auto by = [&](const __m128 (&m)[4], __m128 v) { return AddO(MulO(m[2], All<2>(v)), AddO(MulO(m[0], All<0>(v)), MulO(m[1], All<1>(v)))); };
		const __m128 view[4] = {at(5), at(6), at(7), at(8)}, lights[4] = {at(13), at(14), at(15), _mm_setzero_ps()};
		for (u32 c = 0; c < 3; c++)
		{
			const __m128 column = at(object + c);
			SetReg(o.vf[16 + c], by(view, column));
			SetReg(o.vf[24 + c], _mm_blend_ps(by(lights, column), Reg(vu.VF[24 + c]), 8));
		}
		const __m128 place = at(object + 3);
		__m128 acc = AddO(MulO(view[0], All<0>(place)), MulO(view[1], All<1>(place)));
		SetReg(o.vf[19], AddO(MulO(view[3], One()), AddO(acc, MulO(view[2], All<2>(place)))));

		// The lights' colours: the scene's and the ones of the object's place, mixed.
		const __m128 mix = All<0>(MaxAny(at(object + 7), All<2>(options))), rest = _mm_sub_ps(One(), mix);
		const u32 other = (LaneU(All<2>(options)) & 0xffff) + 21;
		o.lights = other & 0x3ff;
		for (u32 c = 0; c < 4; c++)
			SetReg(o.vf[28 + c], AddO(MulO(at(other + c), mix), MulO(at(17 + c), rest)));

		const __m128 box = at(9), box_from = at(10), wide = All<3>(box);
		SetReg(o.vf[15], options);
		SetReg(o.vf[20], box);
		SetReg(o.vf[21], box_from);
		SetReg(o.vf[22], _mm_blend_ps(MulO(box, wide), box, 12));
		SetReg(o.vf[23], _mm_blend_ps(MulO(box_from, wide), box_from, 12));
		const __m128 fog = at(16);
		SetReg(o.vf[27], fog);

		o.alpha = LaneU(Ftoi0(MinP(MaxP(MulO(All<3>(at(other)), _mm_set1_ps(128.0f)), _mm_setzero_ps()), _mm_set1_ps(128.0f))));
		const __m128 least = All<2>(fog), most = All<3>(fog), w = All<3>(Reg(o.vf[19]));
		o.fog = LaneU(Ftoi4(MinAny(MaxAny(AddO(MulO(One(), least), MulO(w, most)), least), most)));

		// w of the box's farthest corner, and with it the fade's.
		const __m128 near_corner = at(object + 4), size = _mm_sub_ps(at(object + 5), near_corner);
		const __m128 w0 = All<3>(Reg(o.vf[16])), w1 = All<3>(Reg(o.vf[17])), w2 = All<3>(Reg(o.vf[18]));
		const auto grows = [](__m128 v) { return MinP(MaxP(MulO(v, SplatU(0x7f800000)), _mm_setzero_ps()), One()); }; // 1 if v > 0, 0 if not
		const __m128 first = AddO(MulO(w, One()), AddO(AddO(MulO(w0, All<0>(near_corner)), MulO(w1, All<1>(near_corner))), MulO(w2, All<2>(near_corner))));
		acc = AddO(MulO(grows(w0), MulO(All<0>(size), w0)), MulO(grows(w1), MulO(All<1>(size), w1)));
		acc = AddO(acc, MulO(grows(w2), MulO(All<2>(size), w2)));
		const __m128 far_w = AddO(MulO(first, One()), acc);
		const __m128 fade = AddO(MulO(One(), SplatU(0xbf7ff972)), AddO(MulO(far_w, All<0>(options)), MulO(One(), All<1>(options)))); // less than 0.9999
		o.blend = (LaneU(fade) >> 31) != 0;
	}

	FORJA_HOT u32 Half(const u8* p, u32 qw, u32 lane) // an integer of the VU's
	{
		u16 v;
		std::memcpy(&v, p + qw * 16 + lane * 4, 2);
		return v;
	}

	// The things with bones. Their vertices are six qwords (position, colour, normal, texture coordinates, where the matrices of its bones are, and
	// where it goes and the bones' weights), the ones with one bone first, then the ones with two and the ones with three. Each goes to two of
	// the strip's places, with a "don't draw" bit for each one, in the low bits of the normal's x and y.
	constexpr u32 kMostBent = 60; // in the input, and in the strip
	struct alignas(16) Bent
	{
		__m128 at[kMostBent + 4], normal[kMostBent + 4]; // moved by its bones
		__m128 texture[kMostBent + 4], colour[kMostBent + 4], point[kMostBent + 4]; // for the packet; point's w: the planes it's out of
	};
	// Bones: how many the vertices from v to end have.
	template <u32 Bones>
	FORJA_HOT void Bend(const u8* mem, const u8* v, const u8* end, __m128 move, __m128*& at, __m128*& normal)
	{
		for (; v != end; v += 96, at++, normal++)
		{
			const __m128 p = _mm_add_ps(Q(v, 0), move), x = All<0>(p), y = All<1>(p), z = All<2>(p);
			const auto by = [&](const u8* m) {
				return AddO(MulO(Q(m, 3), One()), AddO(AddO(MulO(Q(m, 0), x), MulO(Q(m, 1), y)), MulO(Q(m, 2), z)));
			};
			const u8* const m = mem + Half(v, 4, 0) * 16;
			const __m128 n = Itof0(Q(v, 2));
			*normal = AddO(MulO(Q(m, 2), All<2>(n)), AddO(MulO(Q(m, 0), All<0>(n)), MulO(Q(m, 1), All<1>(n)))); // the first bone's only
			const __m128 first = by(m);
			if constexpr (Bones == 1)
			{
				*at = first;
				continue;
			}
			const __m128 weights = _mm_mul_ps(Itof0(Q(v, 5)), SplatU(0x3b808080)), second = by(mem + Half(v, 4, 1) * 16); // of 255
			__m128 rest = _mm_sub_ps(One(), All<2>(weights));
			if constexpr (Bones == 2)
				*at = AddO(MulO(second, All<2>(weights)), MulO(first, All<0>(rest)));
			else
			{
				rest = _mm_sub_ps(rest, All<3>(weights));
				const __m128 third = by(mem + Half(v, 4, 2) * 16);
				*at = AddO(MulO(third, All<3>(weights)), AddO(MulO(first, All<0>(rest)), MulO(second, All<2>(weights))));
			}
		}
	}
	// From there, as the others, four at a time. v: the input's first vertex, n of them. least: for w, to divide.
	template <bool Cross>
	__attribute__((noinline)) void Finish(const Numbers& k, Bent& bent, const u8* v, u32 n, __m128 least, __m128 alpha)
	{
		for (u32 i = 0; i < n; i += 4, v += 4 * 96)
		{
			__m128 x = bent.at[i], y = bent.at[i + 1], z = bent.at[i + 2], w = bent.at[i + 3];
			Turn(x, y, z, w);
			const Points p = ByMatrix(k, {x, y, z});
			const __m128 q = Inverse(MaxP(p.w, least));
			__m128 px = Ftoi4(MulO(p.x, q)), py = Ftoi4(MulO(p.y, q)), pz = Ftoi4(MulO(p.z, q)), sides = _mm_setzero_ps();
			if constexpr (Cross)
			{
				// Which planes of the two boxes it's out of, by its point in the packet, back to before the division.
				const __m128 back = Inverse(q), sixteenth = _mm_set1_ps(0.0625f), near = MaxP(p.w, k.nearest), sign = Bits(k_sign);
				const __m128 bx = _mm_mul_ps(_mm_mul_ps(Itof0(px), sixteenth), back), by = _mm_mul_ps(_mm_mul_ps(Itof0(py), sixteenth), back);
				const auto more = [&](__m128 value, int bit) { return _mm_and_si128(_mm_cmpgt_epi32(AsI(value), AsI(near)), _mm_set1_epi32(bit)); };
				const auto planes = [&](const __m128 (&scale)[2], const __m128 (&from)[3], int bit) {
					const __m128 sx = AddO(_mm_mul_ps(p.w, from[0]), _mm_mul_ps(bx, scale[0])), sy = AddO(_mm_mul_ps(p.w, from[1]), _mm_mul_ps(by, scale[1]));
					return _mm_or_si128(_mm_or_si128(_mm_or_si128(more(sx, bit), more(_mm_xor_ps(sx, sign), bit << 1)), _mm_or_si128(more(sy, bit << 2), more(_mm_xor_ps(sy, sign), bit << 3))),
						more(from[2], bit << 4));
				};
				sides = AsF(_mm_or_si128(planes(k.outer_by, k.outer_from, 1), planes(k.inner_by, k.inner_from, 0x100)));
			}
			Turn(px, py, pz, sides);
			_mm_store_ps(reinterpret_cast<float*>(&bent.point[i]), px);
			_mm_store_ps(reinterpret_cast<float*>(&bent.point[i + 1]), py);
			_mm_store_ps(reinterpret_cast<float*>(&bent.point[i + 2]), pz);
			_mm_store_ps(reinterpret_cast<float*>(&bent.point[i + 3]), sides);

			const auto texture = [&]<int J>() {
				const __m128 each = All<J>(q);
				bent.texture[i + J] = _mm_shuffle_ps(_mm_mul_ps(Texture(v + J * 96), each), _mm_insert_ps(each, p.w, J << 6 | 3 << 4), 0xe4);
			};
			texture.template operator()<0>();
			texture.template operator()<1>();
			texture.template operator()<2>();
			texture.template operator()<3>();

			__m128 nx = bent.normal[i], ny = bent.normal[i + 1], nz = bent.normal[i + 2], nw = bent.normal[i + 3], c[4];
			Turn(nx, ny, nz, nw);
			Shade<6>(k, {nx, ny, nz}, v, c);
			c[3] = alpha;
			Turn(c[0], c[1], c[2], c[3]);
			for (u32 j = 0; j < 4; j++)
				bent.colour[i + j] = c[j];
		}
	}
	// The third light comes from between the eye and the real one, as far as its strength says: turned with the object, it stays in the registers.
	FORJA_HOT void TurnThird(VECTOR* vf, const u8* mem)
	{
		const __m128 light = MulO(Ld(mem, 29), All<3>(Reg(vf[30])));
		const __m128 strength = AddO(MulO(Reg(vf[26]), All<2>(light)), AddO(MulO(Reg(vf[24]), All<0>(light)), MulO(Reg(vf[25]), All<1>(light))));
		const __m128 v = AddO(_mm_sub_ps(_mm_setzero_ps(), Ld(mem, 31)), MulO(light, All<0>(strength)));
		const __m128 parts = MulO(v, v), size = AddO(AddO(parts, All<1>(parts)), All<2>(parts));
		// About 1 / sqrt(size), by its bits.
		const __m128 about = Ftoi0(AddO(_mm_mul_ps(Itof0(All<0>(size)), _mm_set1_ps(-0.5f)), SplatU(0x4ebe8000)));
		const __m128 to = _mm_add_ps(_mm_mul_ps(MulO(v, about), _mm_set1_ps(0.015625f)), _mm_setzero_ps());
		vf[24].UL[2] = LaneU(to);
		vf[25].UL[2] = LaneU(All<1>(to));
		vf[26].UL[2] = LaneU(All<2>(to));
	}

	FORJA_HOT u32 SignExtend(u32 v) { return static_cast<u32>(static_cast<s32>(static_cast<s16>(v))); }

	// The GIF tag's PRIM, which the game turns some bits of with sums of floats (and loses the low ones: it's in the bits over them).
	FORJA_HOT u32 Prim(u32 tag, bool second, bool blend)
	{
		__m128 v = Itof0(AsF(_mm_cvtsi32_si128(static_cast<int>(tag))));
		if (second)
			v = _mm_add_ps(v, _mm_set1_ps(16777216.0f));
		if (blend)
			v = _mm_add_ps(v, _mm_set1_ps(2097152.0f));
		return LaneU(Ftoi0(v));
	}

	// The parts, wherever they are. They don't have their own addresses in them, so that each place's bytes are compared with the ones that
	// passed the hash once; it's done again when microcode was uploaded.
	enum Part : u32
	{
		kNone,
		kTwoPackets,
		kOnePacket,
		kDome, // the shiny ones
		kBall,
		kBones,
		kParts
	};
	// Where an object's first strip starts: the parts a map needs go one after another behind the library, each one at the next multiple of
	// 0x80, so that a part may be at any of them.
	constexpr u32 kFirstPlace = 0x2b00, kPlaceStep = 0x80, kPlacesCount = (0x4000 - kFirstPlace) / kPlaceStep;
	constexpr u32 kNext[kParts] = {0, 0x148, 0x148, 0x118, 0x118, 0xe8}; // and from there, the other strips
	// A strip's start says by itself which one of kNext is in it, and so its part's place.
	constexpr u32 PlaceOf(u32 start)
	{
		for (const u32 next : {0x148u, 0x118u, 0xe8u})
			if (start >= kFirstPlace + next && (start - next) % kPlaceStep == 0)
				return start - next;
		return 0;
	}
	class Bodies
	{
	public:
		// place: a multiple of kPlaceStep, from kFirstPlace.
		FORJA_HOT Part At(const VURegs& vu, u32 place)
		{
			const u32 gen = g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
			Seen& s = m_seen[(place - kFirstPlace) / kPlaceStep];
			if (!s.looked || s.gen != gen) [[unlikely]]
			{
				s.part = Look(vu.Micro, place);
				s.gen = gen;
				s.looked = true;
			}
			return s.part;
		}

	private:
		struct Seen
		{
			u32 gen;
			bool looked;
			Part part;
		};
		struct Code
		{
			u32 size;
			u64 hash;
			bool have;
			alignas(16) u8 good[0xb20];
			bool Is(const u8* code)
			{
				if (!have)
				{
					if (Hash(code, size) != hash)
						return false;
					std::memcpy(good, code, size);
					have = true;
				}
				return std::memcmp(good, code, size) == 0;
			}
		};
		static u64 Hash(const u8* code, u32 size)
		{
			u64 h = 0xcbf29ce484222325ull;
			for (u32 c = 0; c < size; c++)
				h = (h ^ code[c]) * 0x100000001b3ull;
			return h;
		}
		static constexpr u32 kKeyAt = 0xf0, kKeySize = 0x40; // a piece that tells them apart, but the two shiny ones
		static constexpr u64 kKeys[kParts - 1] = {0xaa10cc5a154b95c8ull, 0xa5351cb1b20bfe3eull, 0xff31dc7589b2e270ull, 0xff31dc7589b2e270ull, 0x6145b96ddda69455ull};
		static constexpr u32 kBonesRoutine = 0x1fa0; // of the library, but only for these
		Seen m_seen[kPlacesCount] = {};
		Code m_codes[kParts - 1] = {{0x698, 0xb54484cd0b808229ull, false, {}}, {0x528, 0x7ce7481b54f72d8cull, false, {}}, {0x780, 0x9e728e5453f56107ull, false, {}},
			{0x7a8, 0x0e97e62f69d6e090ull, false, {}}, {0x3b8, 0xc101b7dd8ae2bc08ull, false, {}}};
		Code m_bones = {0xb20, 0xe26cd91a845a00f8ull, false, {}};

		__attribute__((noinline)) Part Look(const u8* micro, u32 place)
		{
			if (place + kKeyAt + kKeySize > 0x4000)
				return kNone;
			const u64 key = Hash(micro + place + kKeyAt, kKeySize);
			for (const bool seen : {true, false}) // the ones already seen are only compared; the hash is for the rest
				for (u32 i = 0; i < kParts - 1; i++)
					if (m_codes[i].have == seen && key == kKeys[i] && place + m_codes[i].size <= 0x4000 && m_codes[i].Is(micro + place) && (i + 1 != kBones || m_bones.Is(micro + kBonesRoutine)))
						return static_cast<Part>(i + 1);
			return kNone;
		}
	};
	Bodies s_bodies; // the VU thread's only

	bool Leave(Run& r, Reason why)
	{
		r.reason = why;
		return false;
	}

	// What the clipper's list leaves in the packets of the vertices after the last one: in, and out again.
	template <bool Two>
	FORJA_HOT void PutList(Crossing& c, u8* a, u8* b, u32 points, u32 n)
	{
		for (u32 i = 0; c.marked; i++, c.marked &= c.marked - 1)
		{
			const u32 where = (points + 4 * static_cast<u32>(__builtin_ctzll(c.marked)) - 8) & 0x3ff;
			const u32 to = i * 64 + 3 * 16 + 12;
			u32 v;
			std::memcpy(&v, a + to, 4);
			v = (v & 0xfc00) | where;
			std::memcpy(a + to, &v, 4);
			if (Two && i < n)
				std::memcpy(b + to, &v, 4);
		}
	}

	// A strip. start: of the strips of its part; object: it's the first one of its object, which comes before it.
	template <bool Two>
	bool RunStrip(VURegs& vu, const Kicker& kick, Run& r, const u32 start, const bool object)
	{
		constexpr u32 kTag = Two ? kPacket + 2 : kPacket + 4, kPoints = kTag + 1; // the first packet's tag, and its vertices
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff, header = (top + kHeader) & 0x3ff;
		const u32 x = Word(mem, header, 0), y = Word(mem, header, 1), n = x & 0xff, whole = (n + 3) & ~3u;
		const u32 base = vu.VI[14].US[0];
		const bool two_sided = ((object ? kTwoSided : vu.VI[4].US[0]) & y & 0xffff) != 0;
		if (n == 0 || whole > kMost || (two_sided && n < 3)) [[unlikely]]
			return Leave(r, kCount);
		const u32 in = (y + top) & 0x3ff;
		if ((base & (kHalf - 1)) != 0 || (top & (kHalf - 1)) != 0 || (in & (kHalf - 1)) <= kHeader || (in & (kHalf - 1)) + 4 * whole + 4 > kPacket) [[unlikely]]
			return Leave(r, kPlace);

		Object o;
		if (object)
			Prepare(o, vu, mem, top + kObject);
		const VECTOR* const vf = object ? o.vf : vu.VF;
		const u32 way = object ? 6 + 2 * (r.itop & 1) : vu.VF[14].UL[1] & 0xffff;
		const bool cross = way == 8, lit = (x & kLit) != 0, own_alpha = !Two && (x & kOwnAlpha) != 0;
		// The first packet: its tags and what they say, so that all of it can be written before the first one is sent.
		const u32 a = (base & 0x3ff) + kPacket, b = a ^ kHalf;
		const bool blend = object ? o.blend : LdVI(mem, 2, 3) != 0;
		const u32 first = blend || (x & (Two ? kBlendFirst : kBlendSecond)) ? Prim(y, false, true) : y;
		if (!cross && way != 6) [[unlikely]]
			return Leave(r, kPath);
		// An object's first strip may bring its material's registers, in a packet of its own.
		const bool material = object && (r.itop & 2) != 0;
		const u32 bring = header - kHeader + kMaterial + (Two ? 1 : 0);
		u32 registers = 0;
		if (material)
		{
			registers = (LaneU(Ftoi0(All<2>(Q(mem, header - kHeader + kMaterial + (Two ? 0 : 1))))) - (Two ? 2 : 0)) & 0xffff;
			if ((registers & 0x8000) == 0 || kMaterial + (Two ? 2 : 1) + (registers & 0x7fff) > (in & (kHalf - 1))) [[unlikely]]
				return Leave(r, kPath);
		}
		else if (Two && ((Word(mem, a, 0) & 0xffff) != 1 || (Word(mem, a, 1) & 0xfc000000) != 0x10000000)) [[unlikely]]
			return Leave(r, kPath);
		if ((first & 0xfc000000) != 0x40000000) [[unlikely]]
			return Leave(r, kPath);
		const __m128 head = Q(mem, header);
		Numbers k;
		if (!Load(k, vf, head, lit, cross)) [[unlikely]]
			return Leave(r, kNumbers);
		const __m128 by = _mm_and_ps(Q(mem, 4), Ints(~0u, ~0u, Two ? ~0u : 0, Two ? ~0u : 0));
		const bool moved = _mm_movemask_ps(_mm_cmpneq_ps(by, _mm_setzero_ps())) != 0;
		// With one packet it would move the second pair too, by the zw of vf4: what the last strip left there, which the parts here don't keep (see
		// the live registers). So those strips are microVU's, and that pair, which goes nowhere, may be left different in the input.
		if (!Two && moved) [[unlikely]]
			return Leave(r, kPath);
		Crossing c;
		if (cross)
		{
			Look(k, c, mem + in * 16, whole, mem + (in + 4 * whole) * 16);
			if (c.marked & ((1ull << n) - 1)) [[unlikely]] // a triangle to cut: microVU's
				return Leave(r, kPath);
		}

		// From here it's done.
		if (object)
		{
			std::memcpy(&vu.VF[15], &o.vf[15], 17 * sizeof(VECTOR));
			vu.VF[14].UL[1] = way;
			P(mem, 11, Reg(o.vf[22]));
			P(mem, 12, Reg(o.vf[23]));
			P(mem, 34, _mm_blend_ps(Q(mem, 34), Ints(0, 0, o.alpha, o.fog), 12));
			P(mem, 2, _mm_blend_ps(Q(mem, 2), Ints(0, 0, 0, o.blend ? 0x10 : 0), 8));
		}
		u32 more_cycles = object ? 112 : 0;
		if (two_sided)
			more_cycles += TurnNormals(&vf[16], k.move, mem + in * 16, n, (y & (object ? kFirstTurned : vu.VI[3].US[0]) & 0xffff) != 0);
		if (moved) [[unlikely]]
			MoveTexture(mem + in * 16, n, by);
		u8 *const pa = mem + (a + kPoints - kPacket) * 16, *const pb = mem + (b + kPoints - kPacket) * 16;
		if (cross)
			(lit ? Draw<true, true, Two> : Draw<false, true, Two>)(k, mem + in * 16, pa, pb, n, whole, &c);
		else
			(lit ? Draw<true, false, Two> : Draw<false, false, Two>)(k, mem + in * 16, pa, pb, n, whole, nullptr);
		if (own_alpha) [[unlikely]]
			OwnAlpha(k, mem + in * 16, pa, whole);
		const u32 points = base + kPoints;
		if (cross)
			PutList<Two>(c, pa, pb, points, n);
		const auto tag = [&](u32 qw, u32 prim) { P(mem, qw, _mm_blend_ps(head, Ints(0x8000 | n, prim, 0, 0), 3)); };
		if (material)
		{
			const auto xyz = [mem](u32 qw, __m128 v) { P(mem, qw, _mm_blend_ps(v, Q(mem, qw), 8)); };
			if constexpr (Two)
			{
				xyz(a, Ints(1, kTagA, kTagA, 0));
				xyz(b, Ints(1, kTagA, kTagA, 0));
				xyz(a + 1, Q(mem, bring - 1));
				xyz(b + 1, Q(mem, bring));
			}
			xyz(bring, Ints(registers, kTagA, kTagA, 0));
		}
		tag(a + kTag - kPacket, first);
		if constexpr (Two)
			tag(b + kTag - kPacket, Prim(y, true, blend || (x & kBlendSecond)));
		if (material)
			kick((top + kMaterial + (Two ? 1 : 0)) & 0xffff);
		const u32 sent = base + (Two ? kPacket : kTag);
		kick(sent & 0xffff);
		if constexpr (Two)
			kick((sent + kHalf) & 0xffff);
		r.kick_vi = (Two ? sent + kHalf : sent) & 0xffff;

		// The registers. The integers are the program's last values; the ones of jumps, where they came back to.
		const u32 list = cross ? points : 0, ends = points + 4 * n;
		const u32 fours = whole / 4;
		// The fog of four w's that are never drawn: the program is always two fours ahead of the one it finishes.
		const __m128 ahead = AddO(k.fog_from, MulO(Ld(mem, points + 2 + 16 * (fours + 2)), k.fog_by));
		SetReg(vu.VF[2], Two ? _mm_shuffle_ps(Texture(mem + ((in + 4 * n) & 0x3ff) * 16), ahead, 0xee) : ahead);
		vu.VF[13].UL[0] = SignExtend(ends);
		vu.VF[13].UL[1] = SignExtend(points + 4 * whole);
		vu.VF[13].UL[2] = vu.VF[13].UL[3] = SignExtend(list);
		vu.VF[14].UL[0] = LaneU(k.move);
		vu.VF[14].UL[2] = SignExtend(y + top);
		vu.VF[14].UL[3] = SignExtend(points);
		const bool last = (y & kLast) != 0; // of the object
		const auto vi = [&](u32 q, u32 v) { vu.VI[q].US[0] = static_cast<u16>(v); };
		const auto back = [start](u32 at) { return (start + at) / 8; };
		vi(1, last ? kLast : 0);
		vi(2, y);
		if (last)
		{
			vi(3, Two ? ends + kHalf : material ? registers : back(0x300));
			vi(4, back(Two ? 0x4a8 : 0x2e0));
		}
		else // for the next strip
		{
			vi(3, kFirstTurned);
			vi(4, kTwoSided);
		}
		vi(5, own_alpha ? kOwnAlpha : 0);
		vi(6, Two ? back(0x250) : kOwnAlpha);
		vi(9, Two ? x : x & kLit);
		vi(10, list);
		vi(11, list);
		vi(13, material ? 2 : 0);
		if (!Two)
			vi(14, base + kHalf);
		vi(15, object ? (start - 0x48) / 8 : back(Two ? 0x70 : 0x78));
		vu.VI[REG_TPC].UL = last ? 0 : start / 8;
		// The PS2's cycles, by the parts it goes through: within 3 % of microVU's (they only count for the EE's cycle skipping).
		vu.cycle = (Two ? 230 + 108 * fours + 11 * n + n / 4 : 182 + 106 * fours) + (cross ? 25 + 68 * fours : 0) + (lit ? 9 + 3 * fours : 0) + (material ? 16 : 0) +
				   (moved ? 8 + 26 * n : 0) + more_cycles;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		return true;
	}
	// A packet that is always in the memory ends before limit.
	bool Ends(const u8* mem, u32 at, u32 limit)
	{
		while (at < limit)
		{
			const u32 x = Word(mem, at, 0), y = Word(mem, at, 1), n = x & 0x7fff, regs = y >> 28 ? y >> 28 : 16, kind = y >> 26 & 3;
			at += 1 + (kind == 0 ? n * regs : kind == 1 ? (n * regs + 1) / 2 : n);
			if (x & 0x8000)
				return at <= limit;
		}
		return false;
	}

	// A shiny strip: always with the light, one side only, and with its two materials' packets always in the same place.
	template <bool Dome>
	bool RunShiny(VURegs& vu, const Kicker& kick, Run& r, const u32 start, const bool object)
	{
		constexpr u32 kTag = 0xdc, kFirst = 512, kSecond = 522, kOwnMatrix = 507; // the two tags, and after each one its material's packet
		u8* const mem = vu.Mem;
		const u32 top = r.top & 0xffff, header = (top + kHeader) & 0x3ff;
		const u32 n = Word(mem, header, 0) & 0xff, y = Word(mem, header, 1), whole = (n + 3) & ~3u;
		const u32 base = vu.VI[14].US[0], in = (y + top) & 0x3ff;
		if (n == 0 || whole > kMost) [[unlikely]]
			return Leave(r, kCount);
		if ((base & (kHalf - 1)) != 0 || (top & (kHalf - 1)) != 0 || (in & (kHalf - 1)) <= kHeader || (in & (kHalf - 1)) + 4 * whole > kTag) [[unlikely]]
			return Leave(r, kPlace);
		// The program goes on to the vertex after the last four, and the first packet may start there: then it's its tag.
		const u32 a = (base & 0x3ff) + kTag, b = a ^ kHalf, behind = in + 4 * whole;
		const bool over = behind == a;
		if (!over && behind + 4 > (in & kHalf) + kTag && behind != b) [[unlikely]]
			return Leave(r, kPlace);
		if (over && whole == 4) [[unlikely]]
			return Leave(r, kPlace);
		const __m128 count = Ints(0x8000 | n, 0, 0, 0), tag = _mm_blend_ps(Q(mem, kFirst), count, 1);
		alignas(16) u8 after[256] = {};
		std::memcpy(after, mem + behind * 16, 64);
		if (over)
			P(after, 0, tag);
		const u32 way = object ? 6 + 2 * (r.itop & 1) : vu.VF[14].UL[1] & 0xffff;
		const bool cross = way == 8;
		if ((!cross && way != 6) || (Word(mem, kFirst, 1) & 0xfc000000) != 0x40000000 || (Word(mem, kSecond, 1) & 0xfc000000) != 0x40000000 ||
			!Ends(mem, kFirst + 1, kHalf + kTag) || !Ends(mem, kSecond + 1, kHalf + kTag)) [[unlikely]]
			return Leave(r, kPath);
		Object o;
		if (object)
		{
			Prepare(o, vu, mem, top + kObject);
			if (o.lights + 3 >= kOwnMatrix && o.lights <= kOwnMatrix + 3) [[unlikely]] // it would read what it has just written
				return Leave(r, kPlace);
		}
		const __m128 head = Q(mem, header);
		Numbers k;
		Shine shine;
		if (!Load(k, object ? o.vf : vu.VF, head, true, cross) || !LoadShine(shine, mem, object ? top + kObject : kOwnMatrix)) [[unlikely]]
			return Leave(r, kNumbers);
		Crossing c;
		__m128 slid = _mm_setzero_ps();
		if (cross)
		{
			Look(k, c, mem + in * 16, whole, after);
			if (c.marked & ((1ull << n) - 1)) [[unlikely]]
				return Leave(r, kPath);
			slid = object ? Ld(mem, top + kObject + 5) : Reg(vu.VF[2]); // nobody gives it a number: what the register has
		}

		// From here it's done.
		if (object)
		{
			std::memcpy(&vu.VF[15], &o.vf[15], 17 * sizeof(VECTOR));
			vu.VF[14].UL[1] = way;
			for (u32 i = 0; i < 4; i++)
				P(mem, kOwnMatrix + i, Ld(mem, top + kObject + i));
			P(mem, 11, Reg(o.vf[22]));
			P(mem, 12, Reg(o.vf[23]));
			P(mem, 34, _mm_blend_ps(Q(mem, 34), Ints(0, 0, o.alpha, o.fog), 12));
		}
		const u32 points = base + kTag + 1, ends = points + 4 * n;
		u8 *const pa = mem + (a + 1) * 16, *const pb = mem + (b + 1) * 16;
		(cross ? DrawShiny<Dome, true> : DrawShiny<Dome, false>)(k, shine, mem + in * 16, pa, pb, n, whole, after, over, &c, slid);
		if (cross)
			PutList<true>(c, pa, pb, points, n);
		P(mem, a, tag);
		P(mem, b, _mm_blend_ps(Q(mem, kSecond), count, 1));
		kick(kFirst + 1);
		kick((base + kTag) & 0xffff);
		kick(kSecond + 1);
		r.kick_vi = (base + kTag + kHalf) & 0xffff;
		kick(r.kick_vi);

		// The registers, as in RunStrip.
		const u32 list = cross ? points : 0;
		const u8* const last_one = pb + (n - 1) * 64;
		SetReg(vu.VF[2], _mm_blend_ps(Q(last_one, 0), Q(last_one, 1), 8));
		vu.VF[13].UL[0] = SignExtend(ends);
		vu.VF[13].UL[1] = SignExtend(points + 4 * whole);
		vu.VF[13].UL[2] = vu.VF[13].UL[3] = SignExtend(list);
		vu.VF[14].UL[0] = LaneU(k.move);
		vu.VF[14].UL[2] = SignExtend(y + top);
		vu.VF[14].UL[3] = SignExtend(points);
		const bool last = (y & kLast) != 0;
		const auto vi = [&](u32 q, u32 v) { vu.VI[q].US[0] = static_cast<u16>(v); };
		const auto back = [start](u32 at) { return (start + at) / 8; };
		vi(1, last ? kLast : 0);
		vi(2, y);
		vi(3, ends);
		vi(4, back(0x188));
		vi(5, 0);
		vi(6, back(0x148));
		vi(9, shine.own ? 0x10 : 0);
		vi(10, list);
		vi(11, list);
		vi(13, back(0x1c8));
		vi(15, object ? (start - 0x48) / 8 : back(0x10));
		vu.VI[REG_TPC].UL = last ? 0 : start / 8;
		vu.cycle = 184 + 108 * (whole / 4) + (Dome ? 140 : 181) * n + (cross ? 25 + 68 * (whole / 4) : 0) + (object ? 128 : 0);
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		return true;
	}
	// A strip with bones, in one packet.
	bool RunBones(VURegs& vu, const Kicker& kick, Run& r, const u32 start, const bool object)
	{
		u8* const mem = vu.Mem;
		// Its header is at the start, and the packets' places are in the memory, one for each half.
		const u32 top = r.top & 0xffff, header = top & 0x3ff, n = Half(mem, header, 0), y = Word(mem, header, 1), in = (y + top) & 0x3ff;
		const u32 old_base = vu.VI[14].US[0], base = Half(mem, 37, old_base & kHalf ? 1 : 0), a = base & 0x3ff;
		if (n == 0 || n > kMostBent || in <= header) [[unlikely]]
			return Leave(r, kCount);
		const u32 ones = Half(mem, in - 1, 0), twos = Half(mem, in - 1, 1), threes = Half(mem, in - 1, 2), all = ones + twos + threes;
		if (all == 0 || all > kMostBent) [[unlikely]]
			return Leave(r, kCount);
		const u32 way = object ? 24 + 2 * (r.itop & 1) : vu.VF[14].UL[1] & 0xffff;
		const bool cross = way == 26;
		if ((!cross && way != 24) || (cross && n < 3) || (y & 0xfc000000) != 0x40000000) [[unlikely]]
			return Leave(r, kPath);
		// The packet goes apart from the input, the bones and the constants, and every vertex of the input to a vertex of the strip.
		const u32 in_end = in + 6 * all;
		const auto apart = [&](u32 from, u32 to) { return from > 37 && to <= 0x400 && (to <= a || from > a + 4 * n); };
		if (!apart(header, in_end + 18) || a <= 37 || a + 4 * n >= 0x400) [[unlikely]]
			return Leave(r, kPlace);
		const u8* const v = mem + in * 16;
		{
			const __m128i low = _mm_set1_epi32(0xffff);
			__m128i most = _mm_setzero_si128(), least = low, to = _mm_setzero_si128(), odd = _mm_setzero_si128();
			const u8* p = v;
			const auto look = [&](u32 count, __m128i unused) {
				for (const u8* const end = p + count * 96; p != end; p += 96)
				{
					const __m128i bones = _mm_and_si128(AsI(Q(p, 4)), low), place = _mm_and_si128(AsI(Q(p, 5)), low);
					most = _mm_max_epi32(most, _mm_andnot_si128(unused, bones));
					least = _mm_min_epi32(least, _mm_or_si128(unused, bones));
					to = _mm_max_epi32(to, place);
					odd = _mm_or_si128(odd, place);
				}
			};
			const int no = 0x7fffffff;
			look(ones, _mm_setr_epi32(0, no, no, no));
			look(twos, _mm_setr_epi32(0, 0, no, no));
			look(threes, _mm_setr_epi32(0, 0, 0, no));
			const __m128i last = _mm_max_epi32(to, _mm_shuffle_epi32(to, 1));
			most = _mm_max_epi32(most, _mm_max_epi32(_mm_shuffle_epi32(most, 1), _mm_shuffle_epi32(most, 2)));
			least = _mm_min_epi32(least, _mm_min_epi32(_mm_shuffle_epi32(least, 1), _mm_shuffle_epi32(least, 2)));
			if (static_cast<u32>(_mm_cvtsi128_si32(last)) >= 4 * n || (_mm_cvtsi128_si64(odd) & 0x0000000300000003ll) != 0 ||
				!apart(static_cast<u32>(_mm_cvtsi128_si32(least)), static_cast<u32>(_mm_cvtsi128_si32(most)) + 4)) [[unlikely]]
				return Leave(r, kPlace);
		}
		Object o;
		if (object)
			Prepare(o, vu, mem, top + 1);
		else
			std::memcpy(&o.vf[15], &vu.VF[15], 17 * sizeof(VECTOR));
		TurnThird(o.vf, mem);
		// The boxes come from the memory at the end, and the program doesn't look at the signs of the nearest distances.
		const auto same = [&](u32 reg, u32 qw) { return _mm_movemask_epi8(_mm_cmpeq_epi32(AsI(Reg(o.vf[reg])), AsI(Ld(mem, qw)))) == 0xffff; };
		if (((o.vf[21].UL[2] | o.vf[23].UL[2]) >> 31) != 0 || !same(20, 9) || !same(21, 10) || (!object && (!same(22, 11) || !same(23, 12)))) [[unlikely]]
			return Leave(r, kState);
		const __m128 head = Q(mem, header);
		Numbers k;
		if (!Load(k, o.vf, head, true, true)) [[unlikely]]
			return Leave(r, kNumbers);
		Bent bent;
		{
			__m128 *at = bent.at, *normal = bent.normal;
			const u8 *const to2 = v + ones * 96, *const to3 = to2 + twos * 96;
			Bend<1>(mem, v, to2, k.move, at, normal);
			Bend<2>(mem, to2, to3, k.move, at, normal);
			Bend<3>(mem, to3, v + all * 96, k.move, at, normal);
			for (u32 i = 0; i < 3; i++)
				at[i] = normal[i] = _mm_setzero_ps();
		}
		const u32 alpha = object ? o.alpha : Word(mem, 34, 2), fog = object ? o.fog : Word(mem, 34, 3);
		(cross ? Finish<true> : Finish<false>)(k, bent, v, all, All<2>(Reg(o.vf[21])), MinAny(One(), SplatU(alpha)));

		// The triangles: the ones out of a plane of the first box aren't drawn, and the ones that cross the second one are for the clipper.
		alignas(16) u8 out[kMostBent + 36], cut[kMostBent + 36], gone[kMostBent + 20]; // by the strip's place; the first two with two before
		u32 seen_two[2] = {}, time = 0;
		if (cross)
		{
			u64 seen = 0;
			for (u32 i = 0; i < all; i++)
			{
				const u32 planes = LaneU(All<3>(bent.point[i]));
				for (u32 l = 0; l < 2; l++)
				{
					const u32 place = Half(v + i * 96, 5, l) / 4;
					seen |= 1ull << place;
					out[place + 2] = static_cast<u8>(planes);
					cut[place + 2] = static_cast<u8>(planes >> 8);
					gone[place] = static_cast<u8>(0 - (Half(v + i * 96, 2, l) & 1));
				}
			}
			if (seen != (1ull << n) - 1) [[unlikely]] // some have what was there
				return Leave(r, kPath);
			out[0] = out[1] = 0x1f;
			cut[0] = cut[1] = 0;
			u64 for_clipper = 0, never = 0, not_now = 0; // hidden, and out of the box
			for (u32 i = 0; i < n; i += 16)
			{
				const auto three = [i](const u8* p, u32 back) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + 2 - back)); };
				const __m128i zero = _mm_setzero_si128(), all_out = _mm_and_si128(_mm_and_si128(three(out, 0), three(out, 1)), three(out, 2));
				const __m128i any_cut = _mm_or_si128(_mm_or_si128(three(cut, 0), three(cut, 1)), three(cut, 2));
				const __m128i drawn = _mm_andnot_si128(_mm_cmpeq_epi8(any_cut, zero), _mm_cmpeq_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(gone + i)), zero));
				const __m128i in_box = _mm_cmpeq_epi8(all_out, zero);
				for_clipper |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(_mm_and_si128(drawn, in_box)))) << i;
				never |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(gone + i))))) << i;
				_mm_store_si128(reinterpret_cast<__m128i*>(gone + i), _mm_andnot_si128(in_box, drawn));
				not_now |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(_mm_andnot_si128(in_box, drawn)))) << i;
			}
			const u64 those = (1ull << n) - 1;
			if (for_clipper & those) [[unlikely]]
				return Leave(r, kPath);
			time = 29 + 19 * n - 3 * static_cast<u32>(__builtin_popcountll(never & those)) + 5 * static_cast<u32>(__builtin_popcountll(not_now & those));
			seen_two[0] = out[n]; // what is left of the flags in a register
			seen_two[1] = n >= 3 ? cut[n - 1] : 0;
		}

		// From here it's done.
		if (object)
		{
			P(mem, 11, Reg(o.vf[22]));
			P(mem, 12, Reg(o.vf[23]));
			P(mem, 34, _mm_blend_ps(Q(mem, 34), Ints(0, 0, o.alpha, o.fog), 12));
			P(mem, 2, _mm_blend_ps(Q(mem, 2), Ints(0, 0, 0, o.blend ? 0x10 : 0), 8));
		}
		StVI(mem, 37, 2, static_cast<u16>(old_base));
		P(mem, a, _mm_blend_ps(head, Ints((n + 0x8000) & 0xffff, 0, 0, 0), 1));
		u8* const packet = mem + (a + 1) * 16;
		for (u32 i = 0; i < all; i++)
		{
			const __m128 texture = bent.texture[i], colour = bent.colour[i], point = bent.point[i];
			for (u32 l = 0; l < 2; l++)
			{
				const u32 place = Half(v + i * 96, 5, l);
				u8* const to = packet + place * 16;
				P(to, 0, texture);
				P(to, 1, colour);
				std::memcpy(to + 44, &fog, 4);
				P(to, 3, point);
				const u32 hidden = cross && gone[place / 4] ? 0xffff : 0x7fff + (Half(v + i * 96, 2, l) & 1);
				std::memcpy(to + 60, &hidden, 4);
			}
		}
		const bool material = object && (r.itop & 2) != 0;
		if (material)
			kick((top + 9) & 0xffff);
		r.kick_vi = base;
		kick(base);

		// The registers, as in RunStrip.
		const u32 points = base + 1, ends = points + 4 * n, list = cross ? points : 0;
		const auto back = [start](u32 at) { return (start + at) / 8; };
		std::memcpy(&vu.VF[15], &o.vf[15], 17 * sizeof(VECTOR));
		SetReg(vu.VF[2], Ints(0, 0, back(0x1e0), fog));
		vu.VF[13].UL[0] = vu.VF[14].UL[2] = SignExtend(y + top);
		vu.VF[13].UL[1] = SignExtend(points + 4 * ((n + 3) & ~3u));
		vu.VF[13].UL[2] = vu.VF[13].UL[3] = SignExtend(list);
		vu.VF[14].UL[0] = LaneU(k.move);
		vu.VF[14].UL[1] = way;
		vu.VF[14].UL[3] = SignExtend(points);
		const bool last = (y & kLast) != 0;
		const auto vi = [&](u32 q, u32 value) { vu.VI[q].US[0] = static_cast<u16>(value); };
		vi(1, last ? kLast : 0);
		vi(2, y);
		vi(3, last ? (cross ? ends : points) : kFirstTurned);
		vi(4, last ? ends : kTwoSided);
		vi(5, points + 4 * ((n + 3) & ~3u));
		vi(6, back(0x1e0));
		vi(9, cross ? seen_two[1] << 6 | seen_two[0] : 0x7fff + (Half(v + (all - 1) * 96, 2, 1) & 1));
		vi(10, list);
		vi(11, list);
		vi(13, material ? 2 : 0);
		vi(14, old_base + kHalf);
		vi(15, object ? (start - 0x48) / 8 : back(0x38));
		vu.VI[REG_TPC].UL = last ? 0 : start / 8;
		vu.cycle = 176 + 35 * ones + 41 * twos + 80 * threes + (ones ? 24 : 0) + (twos ? 30 : 0) + (threes ? 2 : 0) + time + (object ? 119 : 0);
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		return true;
	}
	FORJA_HOT bool RunPart(VURegs& vu, const Kicker& kick, Run& r, Part part, u32 place, bool object)
	{
		const u32 start = place + kNext[part];
		switch (part)
		{
			case kTwoPackets:
				return RunStrip<true>(vu, kick, r, start, object);
			case kOnePacket:
				return RunStrip<false>(vu, kick, r, start, object);
			case kDome:
				return RunShiny<true>(vu, kick, r, start, object);
			case kBall:
				return RunShiny<false>(vu, kick, r, start, object);
			case kBones:
				return RunBones(vu, kick, r, start, object);
			default:
				return Leave(r, kPath);
		}
	}
	// The object's next strips.
	template <u32 Start>
	bool RunNext(VURegs& vu, const Kicker& kick, Run& r)
	{
		constexpr u32 place = PlaceOf(Start);
		static_assert(place != 0);
		const Part part = s_bodies.At(vu, place);
		if (place + kNext[part] != Start) [[unlikely]]
			return Leave(r, kPath);
		return RunPart(vu, kick, r, part, place, false);
	}
	// 0x0000: whatever ITOP says, in fours of instructions.
	bool RunFirst(VURegs& vu, const Kicker& kick, Run& r)
	{
		const u32 to = ((r.itop * 2) & 0xfff0) * 8;
		if (to < kFirstPlace || to >= 0x4000) [[unlikely]]
			return Leave(r, kPath);
		return RunPart(vu, kick, r, s_bodies.At(vu, to), to, true);
	}

	// ---- The ground: another library, with its own programs from 0x0000. Its strips' vertices are one qword each, whole numbers: a step of the
	// grid (seven bits; the eighth one says that the triangle isn't drawn), the other step, and the two bytes of the height. A strip goes out in
	// a packet, and the same points again in one or two more: a closer texture, if the patch has it, and the light.
	constexpr u32 kMostGround = 80; // what fits before the constants
	constexpr u32 kGroundTag = 6; // the qwords of a packet before its vertices
	// No infinities and no NaNs: with them the only NaNs that may come out are the CPU's own, which are all the same one, in whatever order.
	FORJA_HOT bool Finite(__m128 v)
	{
		const __m128i exponent = _mm_set1_epi32(0x7f800000);
		return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(AsI(v), exponent), exponent)) == 0;
	}
	// One more packet with the points of another one. Each vertex' texture: the steps by scale (and by scale2) and moved, all by Q.
	template <bool Closer>
	FORJA_HOT void GroundLayer(const u8* in, const u8* points, u8* to, u32 n, __m128 colour, __m128 scale, __m128 scale2, __m128 from)
	{
		for (const u8* const end = in + n * 16; in != end; in += 16, points += 64, to += 64)
		{
			const __m128 v = Q(in, 0), q = All<3>(v);
			__m128 st = _mm_mul_ps(v, scale);
			if constexpr (Closer)
				st = _mm_add_ps(_mm_mul_ps(st, scale2), from);
			const __m128 whole = _mm_mul_ps(_mm_shuffle_ps(st, One(), 0x04), q);
			P(to, 0, _mm_blend_ps(whole, Q(to, 0), 8));
			P(to, 1, colour);
			std::memcpy(to + 44, points + 44, 4); // the fog
			P(to, 3, Q(points, 3));
		}
	}
	// Next: the strips after the first one come in through the end of the program, with a comparison of two of its own numbers.
	template <bool Next>
	bool RunGround(VURegs& vu, const Kicker& kick, Run& r)
	{
		u8* const mem = vu.Mem;
		const auto vf = [&vu](u32 q) { return Reg(vu.VF[q]); };
		u32 to = vu.VI[14].US[0];
		const u32 from = vu.VI[7].US[0], n = LdVI(mem, from + 7, 0), in = (from + 8) & 0x3ff, place = to & (kHalf - 1);
		if (n == 0 || n > kMostGround) [[unlikely]]
			return Leave(r, kCount);
		// The constants are from 88 to 103 in each half, and the last qword is one of the program's.
		if ((from & (kHalf - 1)) != 0 || place < 104 || place + kGroundTag + 4 * n >= kHalf) [[unlikely]]
			return Leave(r, kPlace);
		if (vu.VI[3].US[0] != 0 || (Next && vu.VI[8].US[0] == vu.VI[9].US[0])) [[unlikely]] // still more layers: not seen
			return Leave(r, kPath);
		const __m128 fog_limits = _mm_movelh_ps(vf(1), vf(2)), slide = _mm_blend_ps(vf(12), _mm_setzero_ps(), 4); // slide's z is flags
		if (!Finite(fog_limits) || !Finite(All<2>(vf(2))) || !Finite(vf(3)) || !Finite(vf(4)) || !Finite(vf(5)) || !Finite(vf(7)) || !Finite(vf(8)) ||
			!Finite(slide) || !Finite(vf(17))) [[unlikely]]
			return Leave(r, kNumbers);

		// From here it's done.
		const bool closer = vu.VI[2].US[0] != 0 && (vu.VF[12].UL[2] & 1) != 0, light = vu.VI[1].US[0] != 0;
		const __m128 colour = vf(22);
		const u32 last_step = Word(mem, in + n - 1, 0) & 0x7f;
		P(mem, 1023, _mm_mul_ps(vf(0), _mm_set1_ps(50.0f)));
		u8* const v = mem + in * 16;
		u8* packet = mem + (to & 0x3ff) * 16;
		{
			__m128 by_x[4], by_y[4], by_z[4], by_w[4], origin[4];
			Splat(by_x, vf(4));
			Splat(by_y, vf(5));
			Splat(by_z, vf(7));
			Splat(by_w, vf(8));
			Splat(origin, vf(17));
			const __m128 least = All<0>(vf(1)), most = All<1>(vf(1)), depth = All<2>(vf(3));
			const __m128 slide_s = _mm_add_ps(All<0>(slide), _mm_setzero_ps()), slide_t = _mm_add_ps(All<1>(slide), _mm_setzero_ps()), scale = All<3>(slide);
			const auto four = [&]<bool Whole>(u8* p, u8* a, u32 count) {
				__m128 c0 = Q(p, 0), c1 = Q(p, 1), c2 = Q(p, 2), c3 = Q(p, 3);
				Turn(c0, c1, c2, c3);
				const __m128 x = Itof0(AsF(_mm_and_si128(AsI(c0), _mm_set1_epi32(0x7f)))), y = Itof0(c1), z = Itof0(c2), w = Itof0(c3);
				const auto row = [&](u32 l) {
					return _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_add_ps(origin[l], _mm_mul_ps(by_z[l], z)), _mm_mul_ps(by_w[l], w)), _mm_mul_ps(by_y[l], y)), _mm_mul_ps(by_x[l], x));
				};
				const __m128 q = Inverse(row(2));
				__m128 px = Ftoi4(_mm_mul_ps(row(0), q)), py = Ftoi4(_mm_mul_ps(row(1), q)), pz = Ftoi4(_mm_mul_ps(depth, q));
				__m128 skip = AsF(_mm_add_epi32(_mm_and_si128(AsI(c0), _mm_set1_epi32(0x80)), _mm_set1_epi32(0x7f80)));
				const __m128 fog = Ftoi4(MinAny(MaxAny(row(3), least), most));
				const __m128 s = _mm_mul_ps(_mm_add_ps(slide_s, _mm_mul_ps(x, scale)), q), t = _mm_mul_ps(_mm_add_ps(slide_t, _mm_mul_ps(y, scale)), q);
				Turn(px, py, pz, skip);
				const __m128 st[2] = {_mm_unpacklo_ps(s, t), _mm_unpackhi_ps(s, t)}, xy[2] = {_mm_unpacklo_ps(x, y), _mm_unpackhi_ps(x, y)};
				const __m128 zq[2] = {_mm_unpacklo_ps(c2, q), _mm_unpackhi_ps(c2, q)}, point[4] = {px, py, pz, skip};
				const auto put = [&]<int J>() {
					if (!Whole && count <= J)
						return;
					u8* const to_a = a + J * 64;
					const __m128 rest = _mm_insert_ps(All<J>(q), _mm_load_ss(reinterpret_cast<const float*>(to_a + 12)), 3 << 4);
					constexpr int half = J & 1 ? 0xee : 0xe4, halves = J & 1 ? 0xee : 0x44;
					P(to_a, 0, _mm_shuffle_ps(st[J >> 1], rest, half));
					P(to_a, 1, colour);
					StoreLane<J>(to_a, 2, 3, fog);
					P(to_a, 3, point[J]);
					P(p, J, _mm_shuffle_ps(xy[J >> 1], zq[J >> 1], halves)); // for the other layers
				};
				put.template operator()<0>();
				put.template operator()<1>();
				put.template operator()<2>();
				put.template operator()<3>();
			};
			u32 i = 0;
			for (; i + 4 <= n; i += 4)
				four.template operator()<true>(v + i * 16, packet + (kGroundTag + 4 * i) * 16, 4);
			if (i < n)
				four.template operator()<false>(v + i * 16, packet + (kGroundTag + 4 * i) * 16, n - i);
		}
		const auto lane_x = [](__m128 x, __m128 yzw) { return _mm_blend_ps(yzw, x, 1); };
		const auto constant = [mem](u32 qw) { return Q(mem, qw); };
		const __m128 count = Ints(0x8000 + n, 0, 0, 0);
		P(packet, 2, vf(14));
		P(packet, 3, vf(11));
		P(packet, 4, constant(95));
		P(packet, 5, lane_x(count, constant(98)));
		kick((to + 2) & 0xffff);
		r.kick_vi = (to + 2) & 0xffff;
		to += kHalf;

		// The registers, those of the program's own sums too: they are the last vertex's and the last layer's.
		const auto vi = [&vu](u32 q, u32 value) { vu.VI[q].US[0] = static_cast<u16>(value); };
		const u8* const last = packet + (kGroundTag + 4 * (n - 1)) * 16;
		SetReg(vu.VF[6], constant(95));
		SetReg(vu.VF[18], lane_x(Q(last, 3), constant(98)));
		SetReg(vu.VF[19], _mm_blend_ps(Q(last, 0), vf(19), 8));
		const u32 ends = to - kHalf + kGroundTag + 4 * n;
		vi(5, vu.VI[2].US[0] ? 1 : to - kHalf + 2);
		vi(6, vu.VI[2].US[0] ? vu.VF[12].UL[2] & 1 : ends);
		vi(8, 0x7f);
		vi(9, 0x80);
		vi(10, 0x7f80);
		vi(11, 0x8000 + n);
		vi(12, ends);
		vi(13, Word(last, 3, 3));
		vi(15, last_step);
		const auto layer = [&]<bool Closer>(__m128 scale, __m128 scale2, __m128 moved, __m128 t1, __m128 t2, __m128 t3, __m128 t4) {
			const u8* const points = packet;
			packet = mem + (to & 0x3ff) * 16;
			GroundLayer<Closer>(v, points + kGroundTag * 16, packet + kGroundTag * 16, n, colour, scale, scale2, moved);
			P(packet, 0, vf(15));
			P(packet, 1, t1);
			P(packet, 2, t2);
			P(packet, 3, t3);
			P(packet, 4, t4);
			P(packet, 5, lane_x(count, constant(99)));
			kick(to & 0xffff);
			r.kick_vi = to & 0xffff;
			const u32 end = to + kGroundTag + 4 * n;
			vi(5, from + 8 + n);
			vi(6, end);
			vi(10, end + kHalf);
			vi(12, end);
			vi(13, end - n);
			to += kHalf;
			vu.VF[1].UL[3] = Word(last, 2, 3);
		};
		if (closer)
		{
			layer.template operator()<true>(All<2>(vf(2)), All<3>(vf(3)), vf(3), vf(9), vf(13), vf(10), constant(95));
			SetReg(vu.VF[6], lane_x(Q(packet, kGroundTag + 4 * n - 1), constant(99)));
			SetReg(vu.VF[18], constant(95));
		}
		if (light)
		{
			layer.template operator()<false>(All<1>(vf(2)), _mm_setzero_ps(), _mm_setzero_ps(), constant(602), constant(603), constant(604), constant(96));
			SetReg(vu.VF[6], constant(602));
			SetReg(vu.VF[18], constant(603));
			SetReg(vu.VF[19], constant(604));
			SetReg(vu.VF[20], lane_x(Q(packet, kGroundTag + 4 * n - 4), constant(99)));
			SetReg(vu.VF[21], constant(96));
		}
		vi(7, from + kHalf);
		vi(14, to);
		vu.VI[REG_I].UL = 0x42480000; // 50
		vu.VI[REG_TPC].UL = 0x7f8 / 8;
		vu.cycle = 34 + 35 * n + (vu.VI[2].US[0] ? 6 : 0) + (closer ? 24 + 27 * n : 0) + (light ? 27 + 13 * n : 0);
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
		return true;
	}
	const Chunk k_ground[] = {{0x01a0, 0x40, 0xa6b3a1c1d8399047ull}, {0x01a0, 0x668, 0x486a79c5268b507full}};

	// The library, which the parts share (theirs is Bodies', and the bones' routine too): the start, points, colours, fog and second packet, the
	// two sides and the object.
	const Chunk k_library[] = {{0x0100, 0x30, 0x2ef315e0cbea28b1ull}, {0x0000, 0x100, 0x3c5f87ab8fd44e1bull}, {0x03d8, 0xd18, 0x3896eba73348d6b4ull},
		{0x1210, 0x1d0, 0x9ddba5d504e75922ull}, {0x1970, 0x2f0, 0x2dcca4aff7f87f8cull}, {0x1d20, 0x280, 0x8463fe79b901f574ull}};
	constexpr u32 kChunks = sizeof(k_library) / sizeof(k_library[0]);
	constexpr u32 kLiveVF = 0xffffe004, kLiveVI = 0xee7e; // vf2 and vf13-vf31; not vi7, vi8 and vi12
#define BF_START(at) {0x##at, "bf " #at, k_library, kChunks, true, RunNext<0x##at>, {}, true, kLiveVF, kLiveVI, true}
	const Program k_programas[] = {
		// The ones seen in the game, those run the most first.
		BF_START(3948),
		{0x0000, "bf 0000", k_library, kChunks, true, RunFirst, {}, true, kLiveVF, kLiveVI, true},
		BF_START(33c8), BF_START(2c18), BF_START(3018), BF_START(39c8), BF_START(3ac8), BF_START(35c8), BF_START(2be8), BF_START(3448),
		BF_START(2c48), BF_START(2fe8), BF_START(31c8), BF_START(3048), BF_START(34c8),
		// The rest of the places that the five parts give, one or two of them being before the strip's: with other maps' parts it may be there.
		BF_START(3348), BF_START(3748), BF_START(37c8), BF_START(3848), BF_START(38c8), BF_START(3a48), BF_START(3b48), BF_START(3bc8),
		BF_START(3198), BF_START(3318), BF_START(3398), BF_START(3418), BF_START(3598), BF_START(3718), BF_START(3798), BF_START(3818),
		BF_START(3898), BF_START(3918),
		BF_START(3168), BF_START(32e8), BF_START(3368), BF_START(33e8), BF_START(3568), BF_START(36e8), BF_START(3768), BF_START(37e8),
		BF_START(3868), BF_START(38e8), BF_START(3968), BF_START(39e8), BF_START(3a68), BF_START(3ae8), BF_START(3b68), BF_START(3be8),
		{0x01a0, "bf 01a0", k_ground, 2, true, RunGround<false>, {}, true, 0xffffffff, 0xfffe, true},
		{0x07f8, "bf 07f8", k_ground, 2, true, RunGround<true>, {}, true, 0xffffffff, 0xfffe, true},
	};
#undef BF_START
} // namespace

const ForjaShadow::Program* ForjaShadow::ProgramsE(u32& count)
{
	count = sizeof(k_programas) / sizeof(k_programas[0]);
	return k_programas;
}
