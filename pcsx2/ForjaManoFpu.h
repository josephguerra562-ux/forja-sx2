// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: a bone's pose between two keys of an animation. Each key is 64 bits: the frame it's of, and the
// rotation (a quaternion) in four numbers of 10 bits with their signs; the root bone's place is apart, in a list by key. The rotation goes along
// the arc (acos and three sines) or, where both are nearly the same, straight. Bully asks for 30,000 bones a second: 3 % of the EE.
// The arithmetic is COP1's as the recompiler makes it (the EE thread's MXCSR: chopped, denormals as zero), with the same bits. What makes it fast:
//  - COP1's addition drops what the smaller operand has past one guard bit, which only matters when the signs differ. With a power of two of the
//    smaller one's sign added before, the host's own chopping does it: no masks, four sums at once (SumaCuatro), and where the bigger one is
//    a known number (the polynomials) it costs one more addition.
//  - a division or a root rounded to the nearest is made as a double, half of the last bit added and chopped: MXCSR isn't touched.
//  - the three sines go together, and so do the acos' two polynomials and its two divisions.
//  - when the caller is the loop over a skeleton's bones, the next ones are made here too.
// Uses the FPU: with "FPU exacto" it has to be off.
#pragma once

#include "ForjaMano.h"

#include <algorithm>
#include <initializer_list>
#include <smmintrin.h>

namespace ForjaMano
{
	namespace pose
	{
		// Datos::dir, all from gp. P4 is the first of twelve numbers in a row, Q4 of seven, S3 of two.
		enum Direccion { NODO, PISTA, MOVIDOS, ESC_T, ESC_Q, ESC_M, TOPE, P4, Q4, S3 };
		enum Coste { C_ENTRA, C_HUESO, C_RAIZ, C_SIN_MOVIDOS, C_BUSCA, C_G_ENTRA, C_G_MAS, C_G_MENOS, C_G_ARCO, C_G_RECTO, C_M_ENTRA, C_M_MAS, C_M_MENOS, C_M_ARCO, C_M_RECTO, C_LAZO };
		constexpr uint32_t RAM = 0x2000000, SIGNO = 0x80000000u, EXPONENTE = 0x7f800000u;

		static inline __m128 Num(uint32_t v) { return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(v))); }
		static inline __m128i Ent(__m128 v) { return _mm_castps_si128(v); }
		static inline __m128 Flo(__m128i v) { return _mm_castsi128_ps(v); }
		static inline __m128 Todos(__m128 v) { return _mm_shuffle_ps(v, v, 0); }
		static inline uint32_t Bits(__m128 v) { return static_cast<uint32_t>(_mm_cvtsi128_si32(Ent(v))); }

		// What the smaller one adds to the bigger one in COP1. signo: the smaller one's; menor_abs: without it.
		// Half of the bigger one's power of two is a number that, over the smaller one and added to it, keeps just its guard bit. Under it there's nothing to drop.
		static inline __m128 ConGuarda(__m128 mayor, __m128 menor, __m128i menor_abs, __m128 signo)
		{
			const __m128i medio = _mm_sub_epi32(_mm_and_si128(Ent(mayor), _mm_set1_epi32(EXPONENTE)), _mm_set1_epi32(0x00800000));
			const __m128 k = _mm_or_ps(Flo(_mm_and_si128(medio, _mm_cmpgt_epi32(medio, menor_abs))), signo);
			return _mm_or_ps(_mm_sub_ps(_mm_add_ps(k, menor), k), signo);
		}
		// a - b, where 0 <= b <= a.
		static inline __m128 RestaCuatro(__m128 a, __m128 b)
		{
			return _mm_add_ps(a, ConGuarda(a, _mm_or_ps(b, Num(SIGNO)), Ent(b), Num(SIGNO)));
		}
		// SumaFpu, four at once.
		static inline __m128 SumaCuatro(__m128 p, __m128 q)
		{
			const __m128i a = _mm_andnot_si128(_mm_set1_epi32(INT32_MIN), Ent(p)), b = _mm_andnot_si128(_mm_set1_epi32(INT32_MIN), Ent(q));
			const __m128 cambia = _mm_and_ps(_mm_xor_ps(p, q), Flo(_mm_cmpgt_epi32(b, a)));
			const __m128 mayor = _mm_xor_ps(p, cambia), menor = _mm_xor_ps(q, cambia), signo = _mm_and_ps(menor, Num(SIGNO));
			return _mm_add_ps(mayor, ConGuarda(mayor, menor, _mm_min_epi32(a, b), signo));
		}

		// To the nearest: none of the results can be halfway between two floats.
		static inline __m128d Medio(__m128d v) { return _mm_castsi128_pd(_mm_add_epi64(_mm_castpd_si128(v), _mm_set1_epi64x(1ll << 28))); }
		static inline __m128 Divide(__m128 a, __m128 b) { const __m128d n = _mm_cvtps_pd(a); return _mm_cvtpd_ps(Medio(_mm_div_sd(n, _mm_cvtps_pd(b)))); }
		static inline __m128 DivideDos(__m128 a, __m128 b) { return _mm_cvtpd_ps(Medio(_mm_div_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)))); }
		static inline __m128 Raiz(__m128 a) { const __m128d n = _mm_cvtps_pd(a); return _mm_cvtpd_ps(Medio(_mm_sqrt_sd(n, n))); }

		// The coefficients of the acos and the sine (Sun's public fdlibm: every C library has them), as bits.
		inline constexpr uint32_t N_P[6] = {0x3e2aaaabu, 0xbea6b090u, 0x3e4e0aa8u, 0xbd241146u, 0x3a4f7f04u, 0x3811ef08u}, N_Q[5] = {0, 0xc019d139u, 0x4001572du, 0xbf303361u, 0x3d9dc62eu},
								  N_S[7] = {0, 0xbe2aaaabu, 0x3c088889u, 0xb9500d01u, 0x3638ef1bu, 0xb2d72f34u, 0x2f2ec9d3u};

		// A step of a polynomial, c + v, where v is of the other sign and under a quarter of c: (c - k) + (k + v), k being half of c's power of two with
		// v's sign. c - k has to be exact: Resto says so when compiling.
		constexpr uint32_t K(uint32_t c) { return ((c & EXPONENTE) - 0x00800000) | (~c & SIGNO); }
		constexpr uint32_t Resto(uint32_t c)
		{
			const uint32_t m = (c & 0x7fffff) + 0xc00000; // with its 1 and the half, in units of c's last bit
			if (m < 0x1000000)
				return (c & ~0x7fffffu) | (m & 0x7fffff);
			return (m & 1) ? 0 : ((c & ~0x7fffffu) + 0x00800000) | ((m >> 1) & 0x7fffff);
		}
		static_assert(Resto(N_P[3]) && Resto(N_P[2]) && Resto(N_P[1]) && Resto(N_P[0]) && Resto(N_Q[3]) && Resto(N_Q[2]) && Resto(N_Q[1]) && Resto(N_S[5]) && Resto(N_S[4]) && !Resto(N_S[3]) && Resto(N_S[2]) && Resto(N_S[1]));

		struct alignas(16) Cuatro { uint32_t v[4]; };
		static inline __m128 De(const Cuatro& c) { return _mm_load_ps(reinterpret_cast<const float*>(c.v)); }
		constexpr uint32_t UNO = 0x3f800000u;
		constexpr Cuatro Dos(uint32_t a, uint32_t b) { return {{a, b, a, b}}; }
		constexpr Cuatro Igual(uint32_t a) { return {{a, a, a, a}}; }
		inline constexpr Cuatro PQ_5 = {{N_P[5], 0, N_P[5], 0}}, PQ_4 = Dos(N_P[4], N_Q[4]), PQ_K[4] = {Dos(K(N_P[0]), K(UNO)), Dos(K(N_P[1]), K(N_Q[1])), Dos(K(N_P[2]), K(N_Q[2])), Dos(K(N_P[3]), K(N_Q[3]))},
								PQ_R[4] = {Dos(Resto(N_P[0]), Resto(UNO)), Dos(Resto(N_P[1]), Resto(N_Q[1])), Dos(Resto(N_P[2]), Resto(N_Q[2])), Dos(Resto(N_P[3]), Resto(N_Q[3]))};
		inline constexpr Cuatro S_6 = Igual(N_S[6]), S_3 = Igual(N_S[3]), S_K[6] = {{}, Igual(K(N_S[1])), Igual(K(N_S[2])), Igual(K(N_S[3])), Igual(K(N_S[4])), Igual(K(N_S[5]))},
								S_R[6] = {{}, Igual(Resto(N_S[1])), Igual(Resto(N_S[2])), {}, Igual(Resto(N_S[4])), Igual(Resto(N_S[5]))};

		// The game has those same numbers in its memory.
		inline constexpr Cuatro VISTOS[6] = {{{N_P[4], N_P[5], N_P[3], N_P[2]}}, {{N_P[1], N_Q[3], 0, 0}}, {{N_S[5], N_S[6], N_S[4], N_S[1]}}, {{N_Q[4], 0, 0, N_Q[2]}}, {{0, N_Q[1], N_P[0], 0}}, {{N_S[3], N_S[2], 0, 0}}};
		static inline bool Numeros(const uint8_t* p4, const uint8_t* q4, const uint8_t* s3)
		{
			const auto distintos = [](const uint8_t* p, int k) { return _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), Ent(De(VISTOS[k]))); };
			const __m128i r = _mm_or_si128(_mm_or_si128(distintos(p4, 0), distintos(p4 + 32, 2)),
				_mm_or_si128(_mm_or_si128(_mm_blend_epi16(distintos(p4 + 16, 1), _mm_setzero_si128(), 0xf0), _mm_blend_epi16(distintos(q4, 3), _mm_setzero_si128(), 0x3c)),
					_mm_or_si128(_mm_blend_epi16(distintos(q4 + 16, 4), _mm_setzero_si128(), 0xc3), _mm_xor_si128(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s3)), Ent(De(VISTOS[5]))))));
			return _mm_testz_si128(r, r) != 0;
		}

		// How much of each key, u (0 to 1) of the way from a to b, by the arc of cosine x, which is from 0.5625 to 0.9999: 56 degrees to 1. partes: 1 - u, u, 1, 1.
		static inline __m128 Arco(__m128 x, __m128 partes)
		{
			// The acos: z = (1 - x) / 2, and twice the arc sine of its root, which goes in two pieces: s1 with half of the bits, and the rest.
			const __m128 z = _mm_mul_ss(_mm_sub_ss(Num(UNO), x), Num(0x3f000000)), z2 = _mm_moveldup_ps(z);
			const __m128 s = Raiz(z), s1 = _mm_and_ps(s, Num(0xfffff000));
			__m128 pq = _mm_add_ps(_mm_mul_ps(z2, De(PQ_5)), De(PQ_4));
			for (int k = 3; k >= 0; k--)
				pq = _mm_add_ps(_mm_add_ps(_mm_mul_ps(z2, pq), De(PQ_K[k])), De(PQ_R[k]));
			const __m128 rc = DivideDos(_mm_unpacklo_ps(_mm_mul_ss(z, pq), _mm_sub_ss(z, _mm_mul_ss(s1, s1))), _mm_unpacklo_ps(_mm_movehdup_ps(pq), _mm_add_ss(s, s1)));
			__m128 angulo = _mm_add_ss(s1, _mm_add_ss(_mm_movehdup_ps(rc), _mm_mul_ss(rc, s))); // none of them is ever negative: tried with every x
			angulo = _mm_add_ss(angulo, angulo);
			// The sines of its two parts and its own.
			const __m128 y = _mm_mul_ps(Todos(angulo), partes), v = _mm_mul_ps(y, y);
			const auto paso = [&](__m128 r, int k) { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(v, r), De(S_K[k])), De(S_R[k])); };
			__m128 r = paso(paso(De(S_6), 5), 4);
			r = _mm_add_ps(_mm_sub_ps(_mm_add_ps(_mm_mul_ps(v, r), De(S_K[3])), De(S_K[3])), De(S_3));
			r = _mm_mul_ps(_mm_mul_ps(v, y), paso(paso(r, 2), 1)); // under a sixth of y and of the other sign: the same with y's own half
			const __m128 k = _mm_mul_ps(_mm_and_ps(y, Num(EXPONENTE | SIGNO)), Num(0xbf000000));
			const __m128 senos = _mm_add_ps(y, _mm_sub_ps(_mm_add_ps(k, r), k));
			return _mm_mul_ps(senos, Todos(Divide(Num(UNO), _mm_movehl_ps(senos, senos))));
		}

		// The rotation at u between a and b. False: the game's code does it.
		static inline bool Gira(__m128 a, __m128 b, __m128 u, __m128 tope, const uint32_t* coste, uint32_t& ciclos, __m128& sale)
		{
			const __m128 ab = _mm_mul_ps(a, b);
			__m128 x = _mm_add_ss(_mm_add_ss(_mm_add_ss(ab, _mm_movehdup_ps(ab)), _mm_movehl_ps(ab, ab)), _mm_shuffle_ps(ab, ab, 0xff));
			const __m128 menos = _mm_cmplt_ss(x, _mm_setzero_ps()), signo = _mm_and_ps(Todos(menos), Num(SIGNO));
			x = _mm_xor_ps(x, signo);
			b = _mm_xor_ps(b, signo); // the longer arc: the other way
			const __m128 k = _mm_and_ps(_mm_cmplt_ss(u, Num(0x3f000000)), Num(0x3f000000)); // 1 - u, with its guard bit
			const __m128 partes = _mm_movelh_ps(_mm_unpacklo_ps(_mm_sub_ss(_mm_add_ss(Num(UNO), k), _mm_add_ss(k, u)), u), Num(UNO));
			__m128 pesos = partes;
			ciclos += coste[0] + coste[1 + (_mm_movemask_ps(menos) & 1)];
			if (_mm_ucomilt_ss(x, tope))
			{
				if (_mm_ucomilt_ss(x, Num(0x3f100000)))
					return false;
				pesos = Arco(x, partes);
				ciclos += coste[3];
			}
			else
				ciclos += coste[4];
			sale = SumaCuatro(_mm_mul_ps(a, _mm_shuffle_ps(pesos, pesos, 0)), _mm_mul_ps(b, _mm_shuffle_ps(pesos, pesos, 0x55)));
			return true;
		}

		// The code that calls it is the known loop over the bones? Its fingerprint once, and after that it has to be the same words.
		static inline bool EsLazo(const Maquina& m, uint32_t vuelve, uint32_t nodo)
		{
			constexpr int N = 13, ANTES = 8;
			static uint32_t visto = 0, copia[N];
			const uint32_t pc = vuelve - ANTES * 4;
			if ((pc & 3) || pc >= RAM - N * 4)
				return false;
			const uint8_t* const w = m.ram + pc;
			if (vuelve == visto && std::memcmp(w, copia, sizeof copia) == 0)
				return true;
			uint32_t esta[N];
			std::memcpy(esta, w, sizeof esta);
			Firma s;
			if (!Firmar(esta, N, pc, s) || s.h != 0x71fe522a66dc1f66ull || s.n != 1 || s.dir[0] != nodo)
				return false;
			visto = vuelve;
			std::memcpy(copia, esta, sizeof copia);
			return true;
		}

		// The two functions that turn a rotation: the same code but for the root's place. Its cost from "de", five numbers, for Gira.
		inline void CosteGira(const Codigo& c, uint32_t pc, int mas, uint32_t* sale)
		{
			const auto t = [&](int de, int a) { return c.coste(pc, de + mas, a + mas); };
			sale[0] = c.coste(pc, 0, 20 + mas) + t(33, 38);
			sale[1] = t(21, 25);
			sale[2] = t(21, 21) + t(24, 32);
			sale[3] = t(39, 41) + t(43, 50) + t(56, 58) + t(105, 106) + t(155, 266) + t(267, 287);
			sale[4] = t(40, 42) + t(267, 287);
		}

		// Where the numbers are, from the code that turns a rotation.
		inline bool Lugares(const Firma& g, Datos& d)
		{
			const uint32_t p = g.dir[27], q = g.dir[33], s = g.dir[40];
			if (g.dir[0] != p - 4 || g.dir[28] != p + 4 || g.dir[29] != p + 8 || g.dir[30] != p + 12 || g.dir[31] != p + 16 || g.dir[34] != p + 20 || g.dir[37] != p + 32 || g.dir[38] != p + 36 ||
				g.dir[39] != p + 40 || g.dir[42] != p + 44 || g.dir[35] != q + 12 || g.dir[36] != q + 20 || g.dir[32] != q + 24 || g.dir[41] != s + 4)
				return false;
			d.dir[TOPE] = p - 4;
			d.dir[P4] = p;
			d.dir[Q4] = q;
			d.dir[S3] = s;
			return true;
		}
	} // namespace pose

	inline constexpr uint32_t POSE_1 = 0x27bdfea0u, POSE_2 = 0xffbf0050u;

	inline bool EsPose(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace pose;
		Firma s, g, x;
		if (!c.es(pc, 443, 0x4cb54f3fb63b9269ull, s) || s.n != 25)
			return false;
		const uint32_t gira = s.dir[22], mueve = s.dir[19], cual = s.dir[12];
		const auto iguales = [&](std::initializer_list<int> estas) { for (int i : estas) if (s.dir[i] != s.dir[*estas.begin()]) return false; return true; };
		if (!iguales({0, 5}) || !iguales({1, 2, 3, 4, 6, 7, 8, 9}) || !iguales({10, 13, 15, 16}) || !iguales({11, 20, 23}) || !iguales({14, 17, 24}) || !iguales({19, 21}))
			return false;
		if (!c.es(gira, 288, 0x67f615f6a35237ccull, g) || g.n != 43 || !Lugares(g, d) || !c.es(mueve, 305, 0x2d2ab6e75afd1487ull, x) || x.n != 43 || std::memcmp(x.dir, g.dir, 43 * 4) != 0 ||
			!c.es(cual, 11, 0x0e90266ea615d6f1ull, x) || !c.es(x.dir[0], 7, 0x482d1be3b9819d72ull, g))
			return false;
		d.dir[ESC_T] = s.dir[0];
		d.dir[ESC_Q] = s.dir[1];
		d.dir[PISTA] = s.dir[10];
		d.dir[NODO] = s.dir[11];
		d.dir[MOVIDOS] = s.dir[14];
		d.dir[ESC_M] = s.dir[18];
		const auto t = [&](std::initializer_list<int> tramos) { uint32_t n = 0; for (auto p = tramos.begin(); p != tramos.end(); p += 2) n += c.coste(pc, p[0], p[1]); return n; };
		d.coste[C_ENTRA] = t({0, 15, 16, 18, 26, 32, 34, 36, 43, 55, 56, 58, 66, 79, 80, 82, 90, 103, 104, 106, 114, 137, 139, 142, 144, 146, 153, 157, 159, 162, 164, 166, 173, 185, 186, 188, 196, 209, 210, 212,
							  220, 233, 234, 236, 244, 267, 268, 268}) + c.coste(cual, 0, 4) + c.coste(x.dir[0], 0, 3) + c.coste(x.dir[0], 5, 6) + c.coste(cual, 5, 10);
		d.coste[C_HUESO] = t({270, 272, 388, 391, 419, 422, 423, 442});
		d.coste[C_RAIZ] = t({274, 280, 284, 287, 289, 294, 295, 349, 351, 353, 381, 385, 386, 387, 436, 442});
		d.coste[C_SIN_MOVIDOS] = t({281, 283});
		d.coste[C_BUSCA] = t({288, 294});
		CosteGira(c, gira, 0, d.coste + C_G_ENTRA);
		CosteGira(c, mueve, 17, d.coste + C_M_ENTRA);
		// the loop that calls it: a call with what it takes, and the next one's test
		const auto suelto = [&](std::initializer_list<uint32_t> palabras) { uint32_t n = 0; for (uint32_t w : palabras) n += c.ciclos(w); return c.escala(n); };
		constexpr uint32_t LEE = 0x8c000000u, LEE_F = 0xc4000000u, SUMA = 0x00000021u;
		d.coste[C_LAZO] = suelto({LEE, LEE_F, LEE, LEE, LEE, LEE, 0x0000f809u, SUMA}) + suelto({SUMA, 0x24000000u, 0x0000002bu, 0x54000000u, 0xac000000u});
		return true;
	}

	inline uint32_t HazPose(Maquina& m, const Datos& d)
	{
		using namespace pose;
		const uint32_t g = U(m, gp);
		if (g < 0x10000 || g >= RAM - 0x10000)
			return 0;
		const auto global = [&](int cual) { return m.ram + (g + d.dir[cual]); };
		const auto numero = [&](int cual) { return _mm_load_ss(reinterpret_cast<const float*>(global(cual))); };
		const uint8_t* const pista = Dir(m, Lee<uint32_t>(global(PISTA)), 48);
		if (!pista || (Lee<uint32_t>(pista + 24) & 0x300) || !Numeros(global(P4), global(Q4), global(S3)))
			return 0;
		const auto normal = [](__m128 v) { return Bits(v) - 0x30000000u < 0x12000000u; }; // over 0 and neither too small nor too big
		const __m128 tope = numero(TOPE), esc_t = numero(ESC_T), esc_q = numero(ESC_Q), esc_m = numero(ESC_M);
		if (!normal(esc_t) || !normal(esc_q) || !normal(esc_m) || Bits(tope) - 0x3f200000u > 0x5ff000u)
			return 0;
		// each field where it is: its numbers come multiplied by the power of two of its place
		const __m128 pasos_t = _mm_mul_ps(Todos(esc_t), Num(0x3a000000)), pasos_q = _mm_mul_ps(Todos(esc_q), Flo(_mm_setr_epi32(0x35000000, 0x37800000, 0x36000000, 0x38800000)));
		const uint32_t movidos = Lee<uint32_t>(global(MOVIDOS));
		uint32_t nodo = Lee<uint32_t>(global(NODO)), sitio = U(m, a0), clave_a = U(m, a1), clave_b = U(m, a2), t = m.f[12], ciclos = 0;
		const uint8_t* interpola = nullptr;
		bool hecho = false, raiz = false;
		for (;;)
		{
			// One bone.
			uint8_t* const pone = Dir(m, sitio, 36);
			const uint8_t *const ka = Dir(m, clave_a, 8), *const kb = Dir(m, clave_b, 8);
			if (!pone || !ka || !kb || ((sitio | clave_a | clave_b) & 3) || t >= EXPONENTE) // t under 0 or not a number
				break;
			const __m128i a8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(ka)), b8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(kb));
			// The keys' frames, with t in the place of the one that isn't before it (or after), and u.
			const __m128 tt = Num(t), cuadros = _mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(_mm_unpacklo_epi32(a8, b8), _mm_set1_epi32(0x1ff << 11))), pasos_t);
			const __m128 desde = Todos(_mm_min_ps(tt, cuadros)), hasta = _mm_blend_ps(tt, _mm_max_ps(tt, cuadros), 2);
			const __m128 recorre = RestaCuatro(hasta, desde), largo = _mm_movehdup_ps(recorre);
			if (_mm_ucomieq_ss(largo, _mm_setzero_ps()))
				break;
			const __m128 u = Divide(recorre, largo);
			// The rotations.
			const auto giro = [&](__m128i k) {
				const __m128i v = _mm_shuffle_epi8(k, _mm_setr_epi8(0, 1, 2, 3, 2, 3, 4, 5, 3, 4, 5, 6, 5, 6, 7, -1));
				const __m128i signo = _mm_setr_epi32(1 << 20, 1 << 15, 1 << 18, 1 << 13), cuanto = _mm_setr_epi32(0x3ff << 21, 0x3ff << 16, 0x3ff << 19, 0x3ff << 14);
				return _mm_or_ps(_mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(v, cuanto)), pasos_q), Flo(_mm_slli_epi32(_mm_cmpeq_epi32(_mm_and_si128(v, signo), signo), 31)));
			};
			__m128 sale;
			const bool es_raiz = nodo == 1 || movidos == 0;
			uint32_t van = ciclos + d.coste[C_ENTRA];
			if (!Gira(giro(a8), giro(b8), u, tope, d.coste + (es_raiz ? C_M_ENTRA : C_G_ENTRA), van, sale))
				break;
			if (!es_raiz)
			{
				const uint8_t* const p = Dir(m, movidos + nodo * 12, 12); // where it is from its parent: always the same
				if (!p)
					break;
				_mm_storeu_ps(reinterpret_cast<float*>(pone + 8), sale);
				const uint64_t xy = Lee<uint64_t>(p);
				const uint32_t w = Lee<uint32_t>(p + 8);
				Deja(pone + 24, xy);
				Deja(pone + 32, w);
				van += d.coste[C_HUESO];
			}
			else
			{
				// The root's place: its keys are apart, each with the number of the rotation's.
				const uint8_t* const cabeza = Dir(m, Lee<uint32_t>(pista), 20);
				if (!cabeza)
					break;
				const uint32_t claves = Lee<uint32_t>(cabeza + 16), cual = (clave_a - claves) >> 3;
				constexpr uint32_t MAX = 4096;
				const uint8_t* lista = Dir(m, claves + (Lee<uint32_t>(cabeza + 4) + (movidos == 0 ? Lee<uint16_t>(pista + 42) : 0)) * 8, MAX * 8 + 16);
				uint32_t k = 0;
				int64_t queda = std::max<int64_t>(m.libres - van, 1024); // a long search with an event due is the game's: it looks at them in the middle
				while (lista && k < MAX && queda > 0 && Lee<uint16_t>(lista + k * 8) != cual)
				{
					k++;
					queda -= d.coste[C_BUSCA];
				}
				if (!lista || k == MAX || queda <= 0)
					break;
				const __m128i dos = _mm_loadu_si128(reinterpret_cast<const __m128i*>(lista + k * 8));
				const auto lugar = [&](__m128i v) { return _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepi16_epi32(v)), Todos(esc_m)); };
				const __m128 pa = lugar(_mm_srli_si128(dos, 2)), pb = lugar(_mm_srli_si128(dos, 10));
				const __m128 p = SumaCuatro(pa, _mm_mul_ps(Todos(u), SumaCuatro(pb, _mm_xor_ps(pa, Num(SIGNO)))));
				_mm_storeu_ps(reinterpret_cast<float*>(pone + 8), sale);
				_mm_storel_pi(reinterpret_cast<__m64*>(pone + 24), p);
				Deja(pone + 32, _mm_extract_epi32(Ent(p), 2));
				van += d.coste[C_RAIZ] + k * d.coste[C_BUSCA] + (movidos == 0 ? d.coste[C_SIN_MOVIDOS] : 0);
			}
			if (hecho) // what the loop did to come to this one
			{
				Pon(m, s0, nodo);
				Pon(m, s2, sitio);
				Deja(global(NODO), nodo);
			}
			ciclos = van;
			raiz = es_raiz;
			// The next one, if it's the known loop and no event is due.
			if (!hecho)
			{
				hecho = true;
				if (U(m, s0) + 1 >= U(m, s1) || !EsLazo(m, U(m, ra), d.dir[NODO]))
					break;
				interpola = Dir(m, U(m, s4), 76);
			}
			nodo = U(m, s0) + 1;
			if (!interpola || nodo >= U(m, s1) || static_cast<int64_t>(ciclos) >= m.libres || Lee<uint32_t>(interpola + 68) != d.pc)
				break;
			sitio += U(m, s5);
			const uint8_t* const cuadro = Dir(m, sitio, 8);
			if (!cuadro)
				break;
			clave_a = Lee<uint32_t>(cuadro);
			clave_b = Lee<uint32_t>(cuadro + 4);
			t = Lee<uint32_t>(interpola + 4);
			ciclos += d.coste[C_LAZO];
		}
		if (!hecho)
			return 0;
		Pon(m, v0, raiz ? Lee<uint32_t>(global(PISTA)) : 0);
		m.ciclos = ciclos;
		return 1;
	}
} // namespace ForjaMano
