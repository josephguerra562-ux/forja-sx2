// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 362 in the app, "VU1 a mano (Shadow)", group A: 0x0628, 0x0698 and 0x01e0 (ForjaVU1ManoShadowComun.h says how a program looks; the plan
// and the bench: herramientas/de-las-sesiones/2026-12-22/vu1_shadow in the lab).
//
// - 0x0628 is 0x05b0's routine (0x1140, ForjaVU1Mano.cpp) called from another place: the link it leaves in vi14 and 1017.w, the TPC, and 3
//   cycles less (no jump to 0x0598). That file is put in here whole, with its globals renamed and nothing changed, so that neither of the two
//   can break the other; what only its own door uses is static and never called, and the compiler leaves it out.
// - 0x0698 goes right after it: a second texture over the vertices that one left. A short loop (the other pair of ST, times the Q kept in the
//   output's .z), and then the same second pass: where a triangle is really clipped, 05b0's clipper (ClipReal), fed from the memory.
// - 0x01e0 draws shadow volumes: it says how below.

// 05b0's file. Its door and its XGKICK get internal linkage from these two declarations.
[[maybe_unused]] static bool ForjaShadowA05b0(unsigned int run_cycles, unsigned int top);
static void ForjaShadowAKick(unsigned int addr);
#define g_forja_vu1_mano g_forja_shadow_a_mano
#define g_forja_vu1_mano_recorte g_forja_shadow_a_recorte
#define g_forja_vu1_recorte_real g_forja_shadow_a_recorte_real
#define g_forja_vu1_kick_hook g_forja_shadow_a_kick_hook
#define ForjaVU1Mano ForjaShadowA05b0
#define mVU_XGKICK_ ForjaShadowAKick
#include "ForjaVU1Mano.cpp"
#undef g_forja_vu1_mano
#undef g_forja_vu1_mano_recorte
#undef g_forja_vu1_recorte_real
#undef g_forja_vu1_kick_hook
#undef ForjaVU1Mano
#undef mVU_XGKICK_

#include "ForjaVU1ManoShadowComun.h"

namespace
{
	const ForjaShadow::Kicker* s_kick; // the run's
	u8* s_kick_mem;
	u16 s_link; // its vi14
} // namespace

// Every XGKICK of 05b0's code: 1017.w first has this program's link instead of 05b0's (a long packet of the clipper reaches it).
static void ForjaShadowAKick(u32 addr)
{
	ForjaShadow::StVI(s_kick_mem, 1017, 3, s_link);
	(*s_kick)(addr);
}

namespace
{
	FORJA_HOT void Kicks(VURegs& vu, const ForjaShadow::Kicker& kick, u16 link)
	{
		s_kick = &kick;
		s_kick_mem = vu.Mem;
		s_link = link;
	}
	FORJA_HOT void End(VURegs& vu, u32 last) // last: the instruction with the E bit
	{
		vu.VI[REG_TPC].UL = (last + 16) / 8;
		if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
			vu.nextBlockCycles = 0;
	}

	const ForjaShadow::Chunk k_0628[] = {
		{0x0628, 32, 0x94431ffa030dc661ull},
		{0x1140, 720, 0x0556637ae6eea6c4ull},
		{0x1410, 224, 0x4bf3a96a8767e122ull},
		{0x14f0, 504, 0x8019c766b6909645ull},
		{0x16e8, 304, 0x6c1a339f482a6796ull},
		{0x2688, 1848, 0xeef9c743554e877aull},
	};

	// 05b0's clipper isn't always microVU's with an infinity or a NaN in a triangle it clips (which NaN is left), so these two leave those runs
	// to microVU: the positions and the matrices are all it can come from (and, in 0x0698, its ST). The rounding is towards zero.
	FORJA_HOT __m128i Size(__m128 v) { return ForjaShadow::AsI(_mm_and_ps(v, ForjaShadow::Bits(ForjaShadow::k_abs))); }
	FORJA_HOT bool Finite(__m128i most) { return _mm_movemask_epi8(_mm_cmpgt_epi32(most, ForjaShadow::AsI(ForjaShadow::Bits(ForjaShadow::k_max)))) == 0; }
	FORJA_HOT __m128i Matrices(const VURegs& vu)
	{
		__m128i most = _mm_setzero_si128();
		for (int i = 1; i <= 8; i++)
			most = _mm_max_epi32(most, Size(ForjaShadow::Reg(vu.VF[i])));
		for (u32 i = 1004; i < 1008; i++)
			most = _mm_max_epi32(most, Size(ForjaShadow::Ld(vu.Mem, i)));
		return most;
	}

	bool Run0628(VURegs& vu, const ForjaShadow::Kicker& kick, ForjaShadow::Run& r)
	{
		const u32 n = ForjaShadow::LdVI(vu.Mem, r.top, 0) & 0x7fff;
		__m128i most = _mm_setzero_si128();
		for (u32 i = 0; i < n && n <= 339; i++)
			most = _mm_max_epi32(most, Size(ForjaShadow::Ld(vu.Mem, r.top + 1 + 3 * i)));
		most = _mm_max_epi32(_mm_and_si128(most, ForjaShadow::AsI(ForjaShadow::Bits(ForjaShadow::k_xyz))), Matrices(vu));
		if (!Finite(most)) [[unlikely]]
		{
			r.reason = ForjaShadow::kNumbers;
			return false;
		}
		Result x{};
		Kicks(vu, kick, 0x638 / 8);
		if (!(CHECK_VU_OVERFLOW(1) ? Run05b0<true>(vu, r.top, true, true, true, nullptr, x) : Run05b0<false>(vu, r.top, true, true, true, nullptr, x)))
		{
			r.reason = x.reason == kCount ? ForjaShadow::kCount : x.reason == kClipState ? ForjaShadow::kState : x.reason == kSpan || x.reason == kClipCode ? ForjaShadow::kPlace : ForjaShadow::kPath;
			return false;
		}
		vu.VI[14].US[0] = 0x638 / 8;
		vu.cycle -= 3;
		End(vu, 0x638);
		r.kick_vi = x.kick_vi;
		r.div_flag = x.div_flag;
		r.notes[0] = x.n;
		r.notes[1] = x.marks;
		r.notes[2] = x.real_tris;
		return true;
	}

	const ForjaShadow::Chunk k_0698[] = {
		{0x0698, 32, 0xe8d74bed3fcac1a3ull},
		{0x05d0, 88, 0x360a3fc5a577af89ull},
		{0x0f80, 224, 0x11c4bd0649cbb2b8ull},
		{0x13b8, 88, 0x0240ab8f91a15e6eull},
		{0x1410, 224, 0x4bf3a96a8767e122ull},
		{0x14f0, 504, 0x8019c766b6909645ull},
		{0x16e8, 304, 0x6c1a339f482a6796ull},
		{0x2688, 1848, 0xeef9c743554e877aull},
	};

	// 0x0f80: per vertex (three qwords in, three out) the input's second ST (+1.zw) goes to +1.xy, and times the Q the pass before left in the
	// output's +0.z to +0.xy. 0x13b8: 1017, the second pass if there are marks (1017.z), XGKICK vi6. 0x05d0: 1011.x to 1011.w, 1008 to 928,
	// vf17 again, XGKICK 0x3f4.
	bool Run0698(VURegs& vu, const ForjaShadow::Kicker& kick, ForjaShadow::Run& r)
	{
		u8* const mem = vu.Mem;
		const bool limits = CHECK_VU_OVERFLOW(1);
		const u32 top = static_cast<u16>(r.top), n = ForjaShadow::LdVI(mem, top, 0) & 0x7fff, out = ForjaShadow::LdVI(mem, top, 3);
		r.notes[0] = n;
		if (n == 0 || n > 339)
		{
			r.reason = ForjaShadow::kCount;
			return false;
		}
		// The two spans below the clipper's scratch and the constants (0x360 up), and apart.
		const u32 span = 3 * n + 3;
		if (top + span > 0x360 || out + span > 0x360 || (top < out + span && out < top + span))
		{
			r.reason = ForjaShadow::kPlace;
			return false;
		}
		const u32 hist = vu.micro_clipflags[0];
		if (vu.micro_clipflags[1] != hist || vu.micro_clipflags[2] != hist || vu.micro_clipflags[3] != hist)
		{
			r.reason = ForjaShadow::kState;
			return false;
		}
		const u16 vi8 = ForjaShadow::LdVI(mem, 1017, 2);
		Plan pl;
		pl.marks = 0;
		if (vi8 != 0)
		{
			for (u32 i = 0; i < n; i++)
				if (ForjaShadow::LdVI(mem, out + 1 + 3 * i, 3) == 0x8000)
				{
					pl.mark_at[pl.marks++] = static_cast<u16>(i + 1);
					pl.path[i + 1] = ForjaShadow::LdVI(mem, top + 1 + 3 * i, 3) ? 0x80 : 0;
				}
			if (pl.marks == 0 || pl.mark_at[0] < 3) // not what 0x0628 leaves
			{
				r.reason = ForjaShadow::kState;
				return false;
			}
			__m128i most = _mm_setzero_si128(), most_st = most;
			for (u32 i = 0; i < n; i++)
			{
				most = _mm_max_epi32(most, Size(ForjaShadow::Ld(mem, top + 1 + 3 * i)));
				most_st = _mm_max_epi32(most_st, Size(ForjaShadow::Ld(mem, top + 2 + 3 * i)));
			}
			most = _mm_max_epi32(_mm_and_si128(most, ForjaShadow::AsI(ForjaShadow::Bits(ForjaShadow::k_xyz))), _mm_unpackhi_epi64(most_st, most_st));
			if (!Finite(_mm_max_epi32(most, Matrices(vu)))) [[unlikely]]
			{
				r.reason = ForjaShadow::kNumbers;
				return false;
			}
		}
		r.notes[1] = pl.marks;

		// The header, and two vertices at a time. What reads the output's .zw reads what the pass before left there.
		const __m128 vf0 = ForjaShadow::Reg(vu.VF[0]), zero = _mm_setzero_ps(), one = ForjaShadow::All<3>(vf0);
		ForjaShadow::St(mem, out, ForjaShadow::Ld(mem, top));
		u8* in = mem + (top + 2) * 16;
		u8* to = mem + (out + 1) * 16;
		__m128 st = zero, uv = zero;
		for (u32 i = 0; i < n; i += 2, in += 6 * 16, to += 6 * 16)
		{
			const __m128 a = _mm_load_ps(reinterpret_cast<const float*>(in)), b = _mm_load_ps(reinterpret_cast<const float*>(in + 48));
			const __m128 raw = ForjaShadow::AddO(zero, _mm_movehl_ps(b, a));
			st = limits ? ForjaShadow::MulO(ForjaShadow::Limit(raw), one) : raw; // times vf0.w (with the denormals gone, the same number)
			const __m128 qa = _mm_load_ps(reinterpret_cast<const float*>(to)), qb = _mm_load_ps(reinterpret_cast<const float*>(to + 48));
			uv = ForjaShadow::MulO(ForjaShadow::Cl(st, limits), _mm_shuffle_ps(qa, qb, 0xaa));
			_mm_storel_pi(reinterpret_cast<__m64*>(in), raw);
			_mm_storel_pi(reinterpret_cast<__m64*>(to), uv);
			if (i + 1 == n) [[unlikely]]
				break;
			_mm_storeh_pi(reinterpret_cast<__m64*>(in + 48), raw);
			_mm_storeh_pi(reinterpret_cast<__m64*>(to + 48), uv);
			st = _mm_movehl_ps(st, st);
			uv = _mm_movehl_ps(uv, uv);
		}
		// The registers: one vertex further loaded (its ST added to 0; the output's .zw).
		const __m128 next = ForjaShadow::Ld(mem, top + 2 + 3 * n);
		const __m128 v21 = _mm_shuffle_ps(ForjaShadow::AddO(zero, _mm_movehl_ps(next, next)), next, 0xe4);
		const __m128 v25 = _mm_shuffle_ps(st, ForjaShadow::Ld(mem, out + 1 + 3 * n), 0xe4);
		const __m128 v26 = _mm_shuffle_ps(uv, ForjaShadow::Ld(mem, out + 1 + 3 * (n - 1)), 0xe4);
		const __m128 v29 = _mm_insert_ps(ForjaShadow::Reg(vu.VF[29]), ForjaShadow::Reg(vu.VF[17]), 0x30); // .w: vf17.x
		ForjaShadow::StVI(mem, 1017, 1, static_cast<u16>(out));
		ForjaShadow::StVI(mem, 1017, 2, vi8);
		ForjaShadow::StVI(mem, 1017, 3, 0x6a8 / 8);

		u32 cycles = 49 + 11 * n;
		if (pl.marks == 0)
		{
			ForjaShadow::SetReg(vu.VF[21], v21);
			ForjaShadow::SetReg(vu.VF[25], v25);
			ForjaShadow::SetReg(vu.VF[29], v29);
			vu.VI[2].US[0] = 0x8000;
			vu.VI[3].US[0] = 0;
			vu.VI[4].US[0] = static_cast<u16>(top + 1 + 3 * n);
			vu.VI[5].US[0] = static_cast<u16>(out + 1 + 3 * n);
			vu.VI[6].US[0] = static_cast<u16>(out);
			vu.VI[11].US[0] = static_cast<u16>(top);
		}
		else
		{
			// 05b0's second pass, from what the registers and the memory have here.
			ForjaShadow::StVI(mem, 1017, 0, static_cast<u16>(n));
			Kicks(vu, kick, 0x6a8 / 8);
			In in05;
			LoadIn(vu, in05);
			Out o;
			o.vf18 = ForjaShadow::Reg(vu.VF[18]);
			o.vf20 = ForjaShadow::Reg(vu.VF[20]);
			o.vf21 = v21;
			o.vf23 = ForjaShadow::Reg(vu.VF[23]);
			o.vf24 = ForjaShadow::Reg(vu.VF[24]);
			o.vf25 = v25;
			o.vf26 = v26;
			o.vf27 = ForjaShadow::Reg(vu.VF[27]);
			o.vf29 = v29;
			o.accw = _mm_mul_ss(ForjaShadow::All<3>(in05.vf17), one); // the clipper's fog start
			o.q = vu.VI[REG_Q].UL;
			o.div_last = r.div_flag;
			o.div_or = 0;
			o.mac = 0;
			o.vi1 = vu.VI[1].US[0];
			o.vi10 = 2;
			pl.top = static_cast<u16>(top);
			pl.vi6 = static_cast<u16>(out);
			pl.n = n;
			pl.hist = hist;
			pl.vf28 = ForjaShadow::Reg(vu.VF[28]);
			pl.acc2 = ForjaShadow::Reg(vu.ACC);
			const u32 i_reg = vu.VI[REG_I].UL;
			const ::Kicker kick05{mem, true, nullptr}; // "live": ForjaShadowAKick knows whether it's sent or only noted
			RealOut c;
			Result x{};
			cycles += 16 + 8 * n + (limits ? ClipReal<true>(vu, in05, pl, o, kick05, c, x) : ClipReal<false>(vu, in05, pl, o, kick05, c, x));
			if (x.real_tris == 0) // nothing clipped: ACC.w and I are the ones from before
			{
				c.acc = _mm_blend_ps(c.acc, pl.acc2, 0x8);
				c.i_reg = i_reg;
			}
			ApplyReal(vu, pl, c);
			for (int i = 0; i < 4; i++)
				vu.micro_clipflags[i] = c.hist;
			vu.VI[REG_CLIP_FLAG].UL = c.hist;
			r.div_flag = c.div_last;
			r.notes[2] = x.real_tris;
		}
		vu.VI[8].US[0] = vi8;
		kick(out);

		const u16 vi10 = ForjaShadow::LdVI(mem, 1011, 0);
		const __m128 v1008 = ForjaShadow::Ld(mem, 1008);
		ForjaShadow::StVI(mem, 1011, 3, vi10);
		ForjaShadow::St(mem, 928, v1008);
		kick(0x3f4);
		ForjaShadow::SetReg(vu.VF[26], v1008);
		ForjaShadow::SetReg(vu.VF[17], _mm_blend_ps(ForjaShadow::Ld(mem, 976), ForjaShadow::Ld(mem, 996), 0x6));
		vu.VI[9].US[0] = 0x3f4;
		vu.VI[10].US[0] = vi10;
		vu.VI[14].US[0] = 0x6a8 / 8;
		vu.cycle = cycles;
		End(vu, 0x618);
		r.kick_vi = 0x3f4;
		return true;
	}
} // namespace

namespace ForjaShadow
{
	// 0x01e0, a shadow volume: a strip of vertices moved by bones (two qwords each: position; matrix + weight in each lane, .w how many). Each
	// vertex gives two points, itself (vf12) and itself moved along the light (vf15 = vf12 + vf5); both cut against z = 0.1, projected and
	// cut against the 2048 pixels in the middle. From the third vertex on, a triangle that faces the light sends the ten vertices of its prism:
	// one XGKICK each, from two buffers in turn (vi3, vi4), the colour of each pair saying which way it turns on the screen (vf6 or vf7).
	//
	// By hand nothing is written until all of the vertices are worked out (Points), and then the triangles go one by one. What makes it fast:
	// - The program cuts the screen points in eight steps, a CLIP pair each, for every vertex: two thirds of its cycles, and in the dumps
	//   nothing is ever outside. Here one test of the two points; only if it fails the steps are done (Steps).
	// - The bones' loop goes once more than it has bones, with a weight of 0: not done unless it could change something (a -0).
	// - Four of the divisions (two vertices) at a time, and the FTOI4 of a point once, not in each of the three triangles it's in.
	// The constants and the vertices are finite (checked before anything is written): with the VU1 rounding towards zero no number here can be an
	// infinity or a NaN, so microVU's operand clamps would change none and there's one path for both settings.
	namespace Volume
	{
		const Chunk k_code[] = {
			{0x01e0, 16, 0xce9b5f5253af81deull},
			{0x0080, 352, 0xcad59cbb95a6938aull},
			{0x01f0, 4256, 0x080426d2457b4bb4ull},
		};

		constexpr u32 kMost = 128; // vertices; the dumps' batches have up to 38
		constexpr u32 kPacket = 21; // qwords of a prism

		struct Vert
		{
			__m128 p, q; // vf12, vf15
			__m128 sp, sq; // vf18, vf21: on the screen
			__m128 ip, iq; // those by 16, as integers
			__m128 cp, cq; // vf1, vf2: those less 2048 (first, before the division)
		};
		// Three from before the run (vf10-vf12, vf13-vf15...: only moved along), the run's, and one to fill the last pair.
		alignas(64) Vert s_verts[3 + kMost + 1];

		// What happened to a vertex, if anything did.
		enum How : u8
		{
			kNearOut = 1, // the two points behind z = 0.1: no vertex
			kNearCut = 2, // one of them: cut there
			kSteps = 4, // something outside the 2048 pixels: the eight steps
			kStepsOut = 8, // and nothing is left
			kInside = 16, // the first CLIPs give 0 (z within 1024 too): the program goes round the steps
			kNone = kNearOut | kStepsOut
		};
		struct Special
		{
			u32 near_bits; // the first two CLIPs (0.1)
			u32 hist; // kSteps: the clip flag at the end
			u32 q, div_flag; // the last DIV
		};
		alignas(16) u8 s_how[kMost + 16];
		u8 s_over[kMost + 2]; // |x|, |y|, |z| of either point over 1024
		Special s_special[kMost];
		alignas(16) float s_q[2 * kMost + 4]; // 1/w: two a vertex

		// The registers a cut writes (the last vertex's are the run's).
		struct Cut
		{
			__m128 acc; // .xyz
			alignas(16) float v27[4], v28[4];
			u32 lanes; // the ones written: vf27's, vf28's << 4; 0x100 the ACC
			float z26; // vf26.z (near's)
			u16 vi1; // the eight steps'
		};

		struct Batch
		{
			__m128 m1, m2, m3, m4; // 960-963
			__m128 light; // vf5.xyz, 0
			u32 top, n;
			u32 how; // of all of the vertices
			u32 steps; // vertices that went through Steps
			u32 cycles;
			bool refused; // a cut that can't be (Near)
			Cut near, side;
		};

		FORJA_HOT __m128 Partial(const Batch& t, __m128 p) // the ACC before the last column
		{
			return _mm_add_ps(_mm_add_ps(_mm_mul_ps(t.m1, All<0>(p)), _mm_mul_ps(t.m2, All<1>(p))), _mm_mul_ps(t.m3, All<2>(p)));
		}
		FORJA_HOT __m128 ToScreen(const Batch& t, __m128 p) { return _mm_add_ps(Partial(t, p), t.m4); } // p.w is 1
		FORJA_HOT __m128 Rounded(__m128 v) { return _mm_add_ps(v, _mm_setr_ps(2048.0f, 2048.0f, -0.0f, -0.0f)); } // ADDi.xy; .zw as they are
		FORJA_HOT __m128 Centred(__m128 v) { return _mm_sub_ps(v, _mm_setr_ps(2048.0f, 2048.0f, 0.0f, 0.0f)); } // SUBi.xy
		FORJA_HOT float Lane(__m128 v, u32 l)
		{
			alignas(16) float f[4];
			_mm_store_ps(f, v);
			return f[l];
		}
		FORJA_HOT u32 AsU(float v) { return LaneU(_mm_set_ss(v)); }

		// DIV, any number by any other (finite).
		FORJA_HOT float Quotient(float num, float den, u32& flag)
		{
			const __m128 a = _mm_set_ss(num), b = _mm_set_ss(den);
			flag = DivFlag(LaneU(a), LaneU(b));
			if (flag)
				return _mm_cvtss_f32(_mm_or_ps(_mm_and_ps(_mm_xor_ps(a, b), Bits(k_sign)), Bits(k_max)));
			return _mm_cvtss_f32(_mm_div_ss(a, b));
		}

		// Both cuts: vf0 - Q, whose signs (0 - Q negative, 1 - Q not) say whether the edge crosses there; and `out` taken to that place,
		// out * Q + in * (1 - Q).
		FORJA_HOT __m128 Rest(float q) { return _mm_sub_ps(_mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), _mm_set1_ps(q)); }
		FORJA_HOT void Move(__m128& out, __m128 in, float q, __m128 rest, Cut& c)
		{
			c.acc = _mm_mul_ps(out, _mm_set1_ps(q));
			out = _mm_blend_ps(_mm_add_ps(_mm_mul_ps(in, All<3>(rest)), c.acc), out, 0x8);
		}

		// 0x0340: z = 0.1 with one point or both behind it.
		__attribute__((noinline)) void Near(Batch& t, u32 k)
		{
			Vert& v = s_verts[3 + k];
			Special& s = s_special[k];
			const __m128 near = _mm_set1_ps(0.1f);
			s.near_bits = (ClipBits(v.p, near) << 6) | ClipBits(v.q, near);
			if ((s.near_bits & 0x410) == 0)
			{
				s_how[k] = kNearOut;
				t.cycles -= 128;
				return;
			}
			const bool first_in = (s.near_bits & 0x400) != 0;
			__m128& out = first_in ? v.q : v.p;
			const __m128 in = first_in ? v.p : v.q;
			Cut& c = t.near;
			c.z26 = Lane(_mm_sub_ps(in, out), 2);
			const float q = Quotient(Lane(_mm_sub_ps(in, near), 2), c.z26, s.div_flag);
			s.q = AsU(q);
			const __m128 rest = Rest(q);
			const u32 signs = static_cast<u32>(_mm_movemask_ps(rest));
			t.refused |= (signs & 0xc) != 0x4; // with a point at each side of 0.1 Q is between 0 and 1 (but for a 0 with the largest numbers)
			Move(out, in, q, rest, c);
			s_how[k] = kNearCut;
			t.cycles += 23;
			_mm_store_ps(c.v27, rest);
		}

		// 0x0640-0x0d08: the eight steps, of a vertex with something outside: +x, -x, +y, -y, the first point and then the second at each.
		__attribute__((noinline)) void Steps(Batch& t, u32 k, u32 bits_p, u32 bits_q)
		{
			Vert& v = s_verts[3 + k];
			Special& s = s_special[k];
			const __m128 edge = _mm_set1_ps(1024.0f);
			__m128 at[2] = {v.cp, v.cq};
			u32 bits[2] = {bits_p, bits_q}, before = (bits_p << 6) | bits_q;
			Cut& c = t.side;
			c.lanes = 0;
			s_how[k] |= kSteps;
			t.steps++;
			for (u32 step = 0; step < 8; step++)
			{
				const u32 who = step & 1, lane = step >> 2, minus = (step >> 1) & 1;
				const u32 now = (bits[0] << 6) | bits[1];
				s.hist = (before << 12) | now;
				before = now;
				c.vi1 = 0;
				if (!((bits[who] >> (2 * lane + minus)) & 1))
					continue;
				const __m128 in = at[who ^ 1];
				c.v28[lane] = Lane(minus ? _mm_add_ps(in, edge) : _mm_sub_ps(in, edge), lane);
				const float den = Lane(_mm_sub_ps(in, at[who]), lane), q = Quotient(c.v28[lane], den, s.div_flag);
				s.q = AsU(q);
				const __m128 rest = Rest(q);
				const u32 signs = static_cast<u32>(_mm_movemask_ps(rest));
				c.v27[lane] = den;
				c.v27[0] = Lane(rest, 0);
				c.v27[3] = Lane(rest, 3);
				c.lanes |= 0x9 | (0x11u << lane); // vf27.xw and the lane of both
				c.vi1 = static_cast<u16>(((signs & 1) << 7) | ((signs & 8) << 1)); // FMAND 0x90
				if ((signs & 0x9) != 0x1)
				{
					s_how[k] |= kStepsOut;
					t.cycles += 8 * step - 45;
					break;
				}
				t.cycles += step == 7 ? 23 : 24;
				Move(at[who], in, q, rest, c);
				c.lanes |= 0x100;
				bits[who] = ClipBits(at[who], edge);
			}
			v.cp = at[0];
			v.cq = at[1];
			if (!(s_how[k] & kStepsOut))
			{
				v.sp = Rounded(at[0]);
				v.sq = Rounded(at[1]);
			}
		}

		// The vertices that aren't as the dumps' all are, after the others, in order.
		__attribute__((noinline)) void Specials(Batch& t)
		{
			const __m128 edge = _mm_set1_ps(1024.0f);
			for (u32 k = 0; k < t.n; k++)
			{
				Vert& v = s_verts[3 + k];
				if (s_how[k] & kNearOut) // vf18 and vf21 stay
				{
					const Vert& u = s_verts[2 + k];
					v.sp = u.sp;
					v.sq = u.sq;
					v.ip = k ? u.ip : Ftoi4(u.sp);
					v.iq = k ? u.iq : Ftoi4(u.sq);
				}
				else if (s_over[k] != 4 || s_how[k])
				{
					const __m128 p = ToScreen(t, v.p), q = ToScreen(t, v.q);
					Special& s = s_special[k];
					v.sp = _mm_mul_ps(p, _mm_set1_ps(Quotient(1.0f, Lane(p, 3), s.div_flag)));
					const float inv = Quotient(1.0f, Lane(q, 3), s.div_flag);
					s.q = AsU(inv);
					v.sq = _mm_mul_ps(q, _mm_set1_ps(inv));
					v.cp = Centred(v.sp);
					v.cq = Centred(v.sq);
					const u32 bits_p = ClipBits(v.cp, edge), bits_q = ClipBits(v.cq, edge);
					if ((bits_p | bits_q) == 0)
					{
						s_how[k] |= kInside;
						t.cycles -= 82;
					}
					else if ((bits_p | bits_q) & 0xf)
						Steps(t, k, bits_p, bits_q);
					else
					{
						v.sp = Rounded(v.cp);
						v.sq = Rounded(v.cq);
					}
					v.ip = Ftoi4(v.sp);
					v.iq = Ftoi4(v.sq);
				}
				t.how |= s_how[k];
			}
		}

		// Every vertex: moved, cut and projected. Nothing is written but s_*. low: the first qword of what the run writes. exact: the last turn of
		// the bones' loop always done.
		bool Points(Batch& t, const u8* mem, u32 low, Run& r, bool exact)
		{
			const u32 n = t.n;
			const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f), near = _mm_set1_ps(0.1f);
			__m128i most_p = _mm_setzero_si128(), most_w = most_p, most_slot = most_p, minus0 = most_p;
			t.how = 0;
			t.steps = 0;
			t.refused = false;
			for (u32 k = 0; k < n; k += 16)
				_mm_store_si128(reinterpret_cast<__m128i*>(s_how + k), _mm_setzero_si128());
			const u8* in = mem + (t.top + 1) * 16;
			u32 near_some = 0, turns = 0, most_bones = 0;
			t.cycles = 17 + 201 * n; // what a vertex takes if nothing is cut and no triangle ends in it (microVU's, checked in the bench)
			for (u32 k = 0; k < n; k++, in += 32)
			{
				Vert& v = s_verts[3 + k];
				const __m128 pos = Ld(in, 0), w = Ld(in, 1);
				const __m128i whole = _mm_cvttps_epi32(w), slots = _mm_and_si128(whole, _mm_set1_epi32(0xff));
				const __m128 weight = _mm_sub_ps(w, _mm_cvtepi32_ps(whole));
				const u32 bones = static_cast<u32>(_mm_extract_epi16(AsI(w), 6));
				const u32 zeros = static_cast<u32>(_mm_movemask_ps(_mm_cmpeq_ps(w, zero)));
				most_w = _mm_max_epi32(most_w, AsI(_mm_and_ps(w, Bits(k_abs))));
				most_slot = _mm_max_epi32(most_slot, slots);
				most_bones = std::max(most_bones, bones - 1); // from 1 to 3 is what there's room for
				turns += bones;
				const __m128 x = All<0>(pos), y = All<1>(pos), z = All<2>(pos);
				const auto bone = [&](u32 slot) __attribute__((always_inline)) {
					const u8* const m = mem + slot * 64;
					return _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(Ld(m, 0), x), _mm_mul_ps(Ld(m, 1), y)), _mm_mul_ps(Ld(m, 2), z)), Ld(m, 3));
				};
				__m128 sum = _mm_add_ps(zero, _mm_mul_ps(bone(static_cast<u32>(_mm_cvtsi128_si32(slots))), All<0>(weight)));
				// One turn more than it has bones, with the next weight. If that's a 0 (of matrix 0 then: Run01e0 looks at it) it only adds a 0 to each
				// number, which changes none but a -0.
				const u32 last = bones - ((zeros >> (bones & 3)) & 1 & !exact);
				if (last >= 1)
				{
					sum = _mm_add_ps(sum, _mm_mul_ps(bone(static_cast<u32>(_mm_extract_epi16(slots, 2))), All<1>(weight)));
					if (last >= 2)
					{
						sum = _mm_add_ps(sum, _mm_mul_ps(bone(static_cast<u32>(_mm_extract_epi16(slots, 4))), All<2>(weight)));
						if (last >= 3) [[unlikely]]
							sum = _mm_add_ps(sum, _mm_mul_ps(bone(static_cast<u32>(_mm_extract_epi16(slots, 6))), All<3>(weight)));
					}
				}
				const __m128 p = _mm_blend_ps(sum, one, 0x8), q = _mm_add_ps(p, t.light);
				most_p = _mm_max_epi32(most_p, AsI(_mm_and_ps(p, Bits(k_abs))));
				minus0 = _mm_or_si128(minus0, _mm_cmpeq_epi32(AsI(p), AsI(Bits(k_sign))));
				v.p = p;
				v.q = q;
				if (!(_mm_movemask_ps(_mm_cmpgt_ps(_mm_min_ps(p, q), near)) & 4)) [[unlikely]]
				{
					Near(t, k);
					near_some = 1;
				}
				v.cp = ToScreen(t, v.p);
				v.cq = ToScreen(t, v.q);
			}
			t.cycles += 12 * turns;
			// An infinity or a NaN in a position or a matrix would still be in the points.
			const __m128i big = _mm_or_si128(_mm_cmpgt_epi32(most_p, AsI(Bits(k_max))), _mm_cmpgt_epi32(most_w, _mm_set1_epi32(0x4affffff)));
			const __m128i most2 = _mm_max_epi32(most_slot, _mm_srli_si128(most_slot, 8)), most1 = _mm_max_epi32(most2, _mm_srli_si128(most2, 4));
			const bool above = static_cast<u32>(_mm_cvtsi128_si32(most1)) * 4 + 4 > low; // a matrix where the run writes
			if (most_bones > 2 || above || t.refused || _mm_movemask_epi8(big)) [[unlikely]]
			{
				r.reason = most_bones > 2 ? kCount : above ? kPlace : kNumbers;
				return false;
			}
			if (_mm_movemask_epi8(minus0) && !exact) [[unlikely]]
				return Points(t, mem, low, r, true);

			// To the screen, two vertices (four points) at a time.
			s_verts[3 + n].cp = s_verts[2 + n].cp;
			s_verts[3 + n].cq = s_verts[2 + n].cq;
			const __m128 edge = _mm_set1_ps(1024.0f);
			u32 odd = near_some;
			for (u32 k = 0; k < n; k += 2)
			{
				Vert* const v = s_verts + 3 + k;
				const __m128 den = _mm_movehl_ps(_mm_unpackhi_ps(v[1].cp, v[1].cq), _mm_unpackhi_ps(v[0].cp, v[0].cq));
				const __m128 q = DivOne(one, den);
				_mm_store_ps(s_q + 2 * k, q);
				const auto vertex = [&](Vert& u, __m128 qp, __m128 qq) __attribute__((always_inline)) {
					const __m128 cp = Centred(_mm_mul_ps(u.cp, qp)), cq = Centred(_mm_mul_ps(u.cq, qq));
					const __m128 far = _mm_max_ps(_mm_and_ps(cp, Bits(k_abs)), _mm_and_ps(cq, Bits(k_abs)));
					const u32 over = static_cast<u32>(_mm_movemask_ps(_mm_cmpgt_ps(far, edge))) & 7;
					const __m128 sp = Rounded(cp), sq = Rounded(cq);
					u.sp = sp;
					u.sq = sq;
					u.ip = Ftoi4(sp);
					u.iq = Ftoi4(sq);
					u.cp = cp;
					u.cq = cq;
					return over;
				};
				const u32 over0 = vertex(v[0], All<0>(q), All<1>(q)), over1 = vertex(v[1], All<2>(q), All<3>(q));
				s_over[k] = static_cast<u8>(over0);
				s_over[k + 1] = static_cast<u8>(over1);
				odd |= (over0 ^ 4) | (over1 ^ 4);
			}
			if (odd) [[unlikely]]
				Specials(t);
			return true;
		}

		// What the triangles leave for the registers: the last vertex (from 0) that got to each place, -1 none.
		struct Last
		{
			int cull, prism, sent;
			u32 vi1; // of the last prism sent
			u16 vi3, vi4, vi8;
		};

		// 0x0da0-0x1288: each triangle, and the prisms of the ones that face the light.
		void Triangles(Batch& t, u8* mem, const VURegs& vu, const Kicker& kick, Last& l, Run& r)
		{
			const u32 n = t.n;
			const __m128 zero = _mm_setzero_ps();
			const __m128 light_zxy = _mm_shuffle_ps(t.light, t.light, _MM_SHUFFLE(3, 1, 0, 2));
			const __m128 colour[2] = {Reg(vu.VF[6]), Reg(vu.VF[7])};
			u32 vi3 = l.vi3, vi4 = l.vi4, vi8 = 0, sent = 0, cycles = t.cycles;
			const bool clean = !(t.how & kNone);
			for (u32 k = 0; k < n; k++)
			{
				if (!clean)
				{
					if (s_how[k] & kNone)
					{
						vi8 = vi8 * 2 | 1;
						continue;
					}
					vi8 = (vi8 * 2) & 6;
				}
				if (k < 2)
					continue;
				const Vert &v0 = s_verts[1 + k], &v1 = s_verts[2 + k], &v2 = s_verts[3 + k];
				// The plane's normal (.zxy) by the light: ((0 + x) + y) + z, its sign against the vertex's parity.
				const __m128 a = _mm_sub_ps(v0.p, v1.p), b = _mm_sub_ps(v2.p, v1.p);
				const __m128 normal = _mm_sub_ps(_mm_mul_ps(a, _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1))), _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), b));
				const __m128 m = _mm_mul_ps(light_zxy, normal);
				const __m128 side = _mm_add_ss(_mm_add_ss(_mm_add_ss(zero, All<1>(m)), _mm_movehl_ps(m, m)), m);
				const u32 even = k & 1; // vi10 is k + 1
				l.cull = static_cast<int>(k);
				if ((static_cast<u32>(_mm_movemask_ps(side)) & 1) == even)
				{
					cycles += 25;
					continue;
				}
				l.prism = static_cast<int>(k);
				if (vi8 & 7)
				{
					cycles += 34;
					continue;
				}
				// Which way five of the prism's faces turn on the screen: the sign of (b - a) x (c - b) for 1, 2, 4, 5... (0 the first point's, 3 the
				// second's: 1 2 0', 1' 2' 0'...). The first four at a time.
				const __m128 p0 = v0.sp, p1 = v1.sp, p2 = v2.sp, q0 = v0.sq, q1 = v1.sq, q2 = v2.sq;
				const __m128 mid_a = _mm_movelh_ps(p1, q1), mid_b = _mm_movelh_ps(q2, p2);
				const __m128 d1 = _mm_sub_ps(mid_a, _mm_movelh_ps(p0, q0)), e1 = _mm_sub_ps(_mm_movelh_ps(q0, q2), mid_a);
				const __m128 d2 = _mm_sub_ps(mid_b, _mm_movelh_ps(q1, p1)), e2 = _mm_sub_ps(_mm_movelh_ps(p1, p0), mid_b);
				const __m128 c1 = _mm_mul_ps(d1, _mm_shuffle_ps(e1, e1, _MM_SHUFFLE(2, 3, 0, 1))), c2 = _mm_mul_ps(d2, _mm_shuffle_ps(e2, e2, _MM_SHUFFLE(2, 3, 0, 1)));
				const __m128 turn = _mm_sub_ps(_mm_shuffle_ps(c1, c2, _MM_SHUFFLE(2, 0, 2, 0)), _mm_shuffle_ps(c1, c2, _MM_SHUFFLE(3, 1, 3, 1)));
				const __m128 d5 = _mm_sub_ps(p0, p2), e5 = _mm_sub_ps(q2, p0);
				const __m128 c5 = _mm_mul_ps(d5, _mm_shuffle_ps(e5, e5, _MM_SHUFFLE(2, 3, 0, 1)));
				const u32 last_turn = static_cast<u32>(_mm_movemask_ps(_mm_sub_ss(c5, All<1>(c5)))) & 1;
				const u32 sevens = (static_cast<u32>(_mm_movemask_ps(turn)) | (last_turn << 4)) ^ (even ? 0x13 : 0x0c);
				cycles += 84 + (sevens & 1) + ((sevens >> 2) & 1) + (sevens >> 4);

				// Its packet: a colour before each two of its points.
				u8* const to = mem + (vi3 + 1) * 16;
				const __m128 always = colour[1], k1 = colour[sevens & 1], k2 = colour[(sevens >> 1) & 1], k3 = colour[(sevens >> 2) & 1];
				const __m128 k4 = colour[(sevens >> 3) & 1], k5 = colour[sevens >> 4];
				St(to, 0, always);
				St(to, 1, v0.ip);
				St(to, 2, always);
				St(to, 3, v1.ip);
				St(to, 4, k1);
				St(to, 5, v0.iq);
				St(to, 6, k1);
				St(to, 7, v1.iq);
				St(to, 8, k2);
				St(to, 9, v2.iq);
				St(to, 10, k3);
				St(to, 11, v1.ip);
				St(to, 12, k3);
				St(to, 13, v2.ip);
				St(to, 14, k4);
				St(to, 15, v0.ip);
				St(to, 16, k5);
				St(to, 17, v2.iq);
				St(to, 18, k5);
				St(to, 19, v0.iq);
				std::swap(vi3, vi4);
				kick(vi4);
				sent++;
				l.sent = static_cast<int>(k);
				l.vi1 = last_turn ? 2 : 0;
			}
			l.vi3 = static_cast<u16>(vi3);
			l.vi4 = static_cast<u16>(vi4);
			l.vi8 = static_cast<u16>(vi8);
			if (sent)
				r.kick_vi = vi4;
			r.notes[1] = sent;
			t.cycles = cycles;
		}

		// The last CLIP pair of a vertex.
		u32 LastPair(u32 k)
		{
			const Vert& v = s_verts[3 + k];
			const __m128 edge = _mm_set1_ps(1024.0f);
			if (s_how[k] & kNearOut)
				return s_special[k].near_bits;
			if (s_how[k] & kSteps)
				return s_special[k].hist & 0xfff;
			return (ClipBits(v.cp, edge) << 6) | ClipBits(v.cq, edge);
		}

		// The registers, from the last vertex (its two qwords are still in memory) and from the last one that got to each place.
		void Registers(Batch& t, VURegs& vu, const Last& l, Run& r)
		{
			const u8* const mem = vu.Mem;
			const u32 n = t.n, k = n - 1;
			const Vert& v = s_verts[3 + k];
			const u8 how = s_how[k];
			const u32 clip_before = vu.micro_clipflags[0];
			for (u32 i = 0; i < 3; i++)
			{
				const Vert& h = s_verts[n + i];
				SetReg(vu.VF[10 + i], h.p);
				SetReg(vu.VF[13 + i], h.q);
				SetReg(vu.VF[16 + i], h.sp);
				SetReg(vu.VF[19 + i], h.sq);
			}

			// 0x01f0: the bones' loop, its last turn.
			const __m128 pos = Ld(mem, t.top + 1 + 2 * k), w = Ld(mem, t.top + 2 + 2 * k), vf5 = Reg(vu.VF[5]);
			const u32 bones = static_cast<u32>(_mm_extract_epi16(AsI(w), 6));
			const __m128i whole = _mm_cvttps_epi32(w);
			const __m128 weight = _mm_sub_ps(w, _mm_cvtepi32_ps(whole));
			const auto turned = [](__m128 x, u32 by) { return by == 1 ? _mm_shuffle_ps(x, x, 0x39) : by == 2 ? _mm_shuffle_ps(x, x, 0x4e) : by == 3 ? _mm_shuffle_ps(x, x, 0x93) : x; };
			const __m128 weights = turned(weight, bones), wholes = turned(AsF(whole), bones);
			const u32 slot = LaneU(wholes) & 0xffff;
			const u8* const m = mem + (slot & 0xff) * 64;
			__m128 acc = _mm_add_ps(_mm_add_ps(_mm_mul_ps(Ld(m, 0), All<0>(pos)), _mm_mul_ps(Ld(m, 1), All<1>(pos))), _mm_mul_ps(Ld(m, 2), All<2>(pos)));
			const __m128 moved = _mm_add_ps(acc, Ld(m, 3));
			__m128 v26 = turned(wholes, 1), v27 = MulO(Cl(vf5, CHECK_VU_OVERFLOW(1)), SplatU(0xbb449ba6));
			__m128 v28 = _mm_blend_ps(_mm_mul_ps(moved, All<0>(weights)), moved, 0x8);
			__m128 v22 = Ld(m, 0), v23 = Ld(m, 1);
			SetReg(vu.VF[8], pos);
			SetReg(vu.VF[9], weights);
			SetReg(vu.VF[24], Ld(m, 2));
			SetReg(vu.VF[25], Ld(m, 3));
			u16 vi1, vi11, vi12, vi13, vi15, before = 0; // before: vi8 with this vertex still to come
			if (t.how & kNone)
				for (u32 i = 0; i < k; i++)
					before = static_cast<u16>((s_how[i] & kNone) ? before * 2 | 1 : (before * 2) & 6);
			const u16 doubled = static_cast<u16>(before * 2);

			// 0x0340: the near plane.
			const __m128 near = _mm_set1_ps(0.1f);
			const bool cut = (how & kNearCut) != 0;
			v26 = _mm_blend_ps(v26, near, 0x8);
			if (cut)
			{
				v26 = _mm_insert_ps(v26, _mm_set_ss(t.near.z26), 0x20);
				v27 = _mm_blend_ps(v27, _mm_load_ps(t.near.v27), 0xc);
				acc = _mm_blend_ps(t.near.acc, acc, 0x8);
			}
			u32 hist;
			if (how & kNearOut) // the end of the vertex
			{
				hist = (((k ? LastPair(k - 1) : clip_before) << 12) | s_special[k].near_bits) & 0xffffff;
				vi1 = 0x410;
				vi11 = 1;
				vi12 = doubled;
				vi13 = 0x10;
				vi15 = 0x180 / 8;
				vu.VI[REG_I].UL = 0x3dcccccd;
			}
			else
			{
				// 0x04f8: the projection, and the steps.
				v26 = _mm_blend_ps(_mm_set1_ps(1024.0f), v26, 0x4);
				acc = Partial(t, v.q);
				vu.VI[REG_I].UL = 0x45000000;
				vi1 = 0;
				vi11 = 6;
				vi12 = doubled;
				vi13 = 0x80;
				vi15 = 0x190 / 8;
				const u32 pair = LastPair(k);
				hist = (pair << 12) | pair;
				if (how & kInside)
				{
					vi13 = cut ? 0x20 : 0x10;
					hist = ((cut ? s_special[k].near_bits : (ClipBits(v.p, near) << 6) | ClipBits(v.q, near)) << 12) | pair;
				}
				else if (how & kSteps)
				{
					hist = s_special[k].hist;
					vi1 = t.side.vi1;
					if (how & kStepsOut)
						vi11 = 1;
					if (const u32 lanes = t.side.lanes)
					{
						if (lanes & 0x100)
							acc = _mm_blend_ps(t.side.acc, acc, 0x8);
						alignas(16) float f27[4], f28[4];
						_mm_store_ps(f27, v27);
						_mm_store_ps(f28, v28);
						for (u32 i = 0; i < 4; i++)
						{
							if ((lanes >> i) & 1)
								f27[i] = t.side.v27[i];
							if ((lanes >> (4 + i)) & 1)
								f28[i] = t.side.v28[i];
						}
						v27 = _mm_load_ps(f27);
						v28 = _mm_load_ps(f28);
					}
				}
			}

			// 0x0da0: the triangle.
			if (l.cull == static_cast<int>(k))
			{
				const __m128 a = _mm_sub_ps(s_verts[1 + k].p, s_verts[2 + k].p), b = _mm_sub_ps(v.p, s_verts[2 + k].p);
				const __m128 first = _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2)));
				const __m128 second = _mm_mul_ps(_mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 1, 0, 2)));
				v26 = _mm_blend_ps(_mm_sub_ps(first, second), v26, 0x8);
				const __m128 by_light = _mm_mul_ps(vf5, v26);
				const __m128 xy = _mm_add_ss(_mm_add_ss(_mm_setzero_ps(), by_light), All<1>(by_light));
				const __m128 side = _mm_add_ss(xy, All<2>(by_light));
				acc = _mm_move_ss(_mm_blend_ps(first, acc, 0x8), xy);
				v27 = _mm_move_ss(_mm_blend_ps(by_light, a, 0x8), side);
				v28 = b;
				vi1 = (_mm_movemask_ps(side) & 1) ? 0x80 : 0;
				vi11 = 1;
				vi12 = static_cast<u16>(n & 1);
				vi13 = 0x80;
				vi15 = 0x1b0 / 8;
				if (l.prism == static_cast<int>(k)) // 0x0ea8
				{
					vi15 = 0x1c0 / 8;
					vi1 = l.vi8 & 7;
					v26 = s_verts[1 + k].ip;
					v27 = s_verts[2 + k].ip;
					v28 = v.ip;
					if (l.sent == static_cast<int>(k))
					{
						const __m128 d = _mm_sub_ps(s_verts[1 + k].sp, v.sp), e = _mm_sub_ps(v.sq, s_verts[1 + k].sp);
						v22 = _mm_blend_ps(v22, d, 0x3);
						v23 = _mm_blend_ps(v23, e, 0x3);
						acc = _mm_move_ss(acc, _mm_mul_ss(d, All<1>(e)));
						vi1 = static_cast<u16>(l.vi1);
						vi11 = 2;
					}
				}
			}
			SetReg(vu.VF[22], v22);
			SetReg(vu.VF[23], v23);
			SetReg(vu.VF[26], v26);
			SetReg(vu.VF[27], v27);
			SetReg(vu.VF[28], v28);
			SetReg(vu.ACC, acc);
			if (l.prism >= 0)
			{
				SetReg(vu.VF[29], s_verts[1 + l.prism].iq);
				SetReg(vu.VF[30], s_verts[2 + l.prism].iq);
			}
			if (l.cull > l.prism)
				vu.VF[29].F[0] = 1.0f;
			if (l.sent >= 0)
			{
				SetReg(vu.VF[31], s_verts[3 + l.sent].iq);
				vu.VI[6].US[0] = static_cast<u16>(l.vi4 + 1);
			}

			// The last vertex projected, with the last DIV.
			int p = static_cast<int>(k);
			while (p >= 0 && (s_how[p] & kNearOut))
				p--;
			if (p >= 0)
			{
				SetReg(vu.VF[1], s_verts[3 + p].cp);
				SetReg(vu.VF[2], s_verts[3 + p].cq);
				SetReg(vu.VF[3], t.m3);
				SetReg(vu.VF[4], t.m4);
				const bool special = s_how[p] || s_over[p] != 4;
				const u32 q = special ? s_special[p].q : AsU(s_q[2 * p + 1]);
				vu.VI[REG_Q].UL = vu.pending_q = q;
				r.div_flag = special ? s_special[p].div_flag : (q & 0x7fffffff) == 0x7f7fffff ? 0x2080000 : 0; // 1/w is only that big by 0
			}

			vu.VI[1].US[0] = vi1;
			vu.VI[2].US[0] = static_cast<u16>(t.top);
			vu.VI[3].US[0] = l.vi3;
			vu.VI[4].US[0] = l.vi4;
			vu.VI[5].US[0] = static_cast<u16>(t.top + 1 + 2 * n);
			vu.VI[7].US[0] = 0;
			vu.VI[8].US[0] = l.vi8;
			vu.VI[9].US[0] = static_cast<u16>(2 - n);
			vu.VI[10].US[0] = static_cast<u16>(n);
			vu.VI[11].US[0] = vi11;
			vu.VI[12].US[0] = vi12;
			vu.VI[13].US[0] = vi13;
			vu.VI[15].US[0] = vi15;
			vu.VI[REG_CLIP_FLAG].UL = hist;
			for (int i = 0; i < 4; i++)
				vu.micro_clipflags[i] = hist;
		}

		// The matrix of the bones' loop's last turn, from a vertex's second qword.
		FORJA_HOT u32 LastSlot(__m128 w)
		{
			alignas(16) u32 lanes[4];
			_mm_store_si128(reinterpret_cast<__m128i*>(lanes), _mm_cvttps_epi32(w));
			return lanes[_mm_extract_epi16(AsI(w), 6) & 3] & 0xff;
		}

		bool Run01e0(VURegs& vu, const Kicker& kick, Run& r)
		{
			u8* const mem = vu.Mem;
			Batch t;
			t.top = r.top & 0xffff;
			t.n = LdVI(mem, t.top, 0) & 0x7fff;
			r.notes[0] = t.n;
			if (t.n == 0 || t.n > kMost)
			{
				r.reason = kCount;
				return false;
			}
			// The two buffers, the vertices and the matrix, apart and not round the memory's end.
			const u32 a = vu.VI[3].US[0], b = vu.VI[4].US[0], end = t.top + 1 + 2 * t.n;
			const auto apart = [](u32 x, u32 nx, u32 y, u32 ny) { return x + nx <= y || y + ny <= x; };
			if (end > 1024 || a + kPacket > 1024 || b + kPacket > 1024 || !apart(a, kPacket, b, kPacket) || !apart(a, kPacket, t.top, end - t.top) ||
				!apart(b, kPacket, t.top, end - t.top) || !apart(a, kPacket, 960, 4) || !apart(b, kPacket, 960, 4) || !apart(t.top, 1, 960, 4))
			{
				r.reason = kPlace;
				return false;
			}
			for (int i = 1; i < 4; i++)
				if (vu.micro_clipflags[i] != vu.micro_clipflags[0])
				{
					r.reason = kState;
					return false;
				}
			t.m1 = Ld(mem, 960);
			t.m2 = Ld(mem, 961);
			t.m3 = Ld(mem, 962);
			t.m4 = Ld(mem, 963);
			t.light = _mm_and_ps(Reg(vu.VF[5]), Bits(k_xyz));
			const auto big = [](__m128 v) { return _mm_cmpgt_epi32(AsI(_mm_and_ps(v, Bits(k_abs))), AsI(Bits(k_max))); };
			__m128i some = _mm_or_si128(_mm_or_si128(_mm_or_si128(big(t.m1), big(t.m2)), _mm_or_si128(big(t.m3), big(t.m4))), big(t.light));
			// Matrix 0 (the turns with no weight) and the last turn's of the last vertex (its .w too, in the registers).
			const u32 slot = LastSlot(Ld(mem, end - 1));
			for (u32 i = 0; i < 4; i++)
				some = _mm_or_si128(some, _mm_or_si128(big(Ld(mem, i)), big(Ld(mem, slot * 4 + i))));
			if (_mm_movemask_epi8(some))
			{
				r.reason = kNumbers;
				return false;
			}
			for (u32 i = 0; i < 3; i++)
			{
				s_verts[i].p = Reg(vu.VF[10 + i]);
				s_verts[i].q = Reg(vu.VF[13 + i]);
				s_verts[i].sp = Reg(vu.VF[16 + i]);
				s_verts[i].sq = Reg(vu.VF[19 + i]);
			}
			if (!Points(t, mem, std::min({a, b, t.top}), r, false))
				return false;

			// 0x0080: the header: its count gone, and the rest of it for the two packets' tags.
			const __m128 header = Ld(mem, t.top);
			StVI(mem, t.top, 0, 0x8000);
			St(mem, a, _mm_blend_ps(header, Ld(mem, a), 0x1));
			St(mem, b, _mm_blend_ps(header, Ld(mem, b), 0x1));
			Last l{-1, -1, -1, 0, static_cast<u16>(a), static_cast<u16>(b), 0};
			Triangles(t, mem, vu, kick, l, r);
			Registers(t, vu, l, r);
			r.notes[2] = t.steps;
			vu.cycle = t.cycles;
			vu.VI[REG_TPC].UL = 0x1e0 / 8;
			if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
				vu.nextBlockCycles = 0;
			return true;
		}
	} // namespace Volume
} // namespace ForjaShadow

namespace
{
	const ForjaShadow::Program k_programas[] = {
		{0x01e0, "01e0", ForjaShadow::Volume::k_code, 3, true, ForjaShadow::Volume::Run01e0, {"vértices", "XGKICK", "con recorte"}},
		{0x0628, "0628", k_0628, 6, true, Run0628, {"vértices", "marcados", "recortados"}},
		{0x0698, "0698", k_0698, 8, true, Run0698, {"vértices", "marcados", "recortados"}},
	};
} // namespace

const ForjaShadow::Program* ForjaShadow::ProgramsA(u32& count)
{
	count = 3;
	return k_programas;
}
