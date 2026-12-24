// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: a moving sphere against a triangle and against a box (its six faces, of four corners each). The game
// asks how far it goes along its way until it touches: the face, one of its corners (the way back from the corner against the sphere) or one of
// its sides (the plane of the side and the way, then the sphere's circle in it). In Bully's heavy places it's about 2 % of the EE; of the calls
// recorded there, a triangle was touched one time out of ten and a box never.
// So here the corners and the sides go four at a time with plain SSE operations and what they may be off by: where the answer is certain (nearly
// always "it doesn't touch"), that is all. Where it isn't, or where it touches, the numbers are made as the game makes them, with COP1's
// arithmetic as the recompiler has it: the same bits.
// How far off: GRANO is more than twice what one of COP1's sums or products is off by, relative to its largest operand; each limit below counts all
// the ones the game makes and the ones made here, at least twice. The numbers are under a million (2^20): nothing overflows.
#pragma once

#include "ForjaMano.h"
#include "ForjaManoChoque.h" // SumaFpu

#include <smmintrin.h>

namespace ForjaMano
{
	namespace esfera
	{
		enum Direccion { TOPE_DE_FRENTE, LEJISIMOS, CASOS }; // two numbers of the game's, from gp; the box's table of faces
		enum Coste { C_ESPALDAS, C_PASADA, C_NADA, C_DETRAS, C_FRENTE, C_T1, C_T2, C_T3, C_T4, C_DENTRO, C_CARA, C_P_ANTES, C_P_LEJOS, C_P_MEJOR, C_L_PARALELO, C_L_ANTES, C_L_FUERA, C_L_LEJOS, C_L_MEJOR, C_TOCA, C_CAJA, C_CAJA_NO, C_CAJA_SI, C_P_UNA };
		enum Cual { NADA = -1, CARA, PUNTA, LADO };

		inline constexpr float GRANO = 4.76837158203125e-7f; // 2^-21
		inline constexpr uint32_t MILLON = 0x49800000; // 2^20
		inline constexpr uint32_t MAXIMO = 0x7f7fffff;
		inline constexpr uint32_t LARGO = 20000; // the PS2's cycles that a call may take in one go

		static inline __m128i Ent(__m128 v) { return _mm_castps_si128(v); }
		static inline __m128 Flo(__m128i v) { return _mm_castsi128_ps(v); }
		static inline __m128 Uno(float v) { return _mm_set_ss(v); }
		static inline __m128 Los4(float v) { return _mm_set1_ps(v); }
		static inline __m128 Sin(__m128 v) { return _mm_and_ps(v, Flo(_mm_set1_epi32(INT32_MAX))); } // without its sign
		static inline __m128 Menos(__m128 v) { return _mm_xor_ps(v, Flo(_mm_set1_epi32(INT32_MIN))); }
		template <int K> static inline __m128 En(__m128 v) { return _mm_shuffle_ps(v, v, K * 0x55); }
		static inline uint32_t Bits(__m128 v) { return static_cast<uint32_t>(_mm_cvtsi128_si32(Ent(v))); }
		static inline __m128 Trae(const uint8_t* p) { return _mm_loadu_ps(reinterpret_cast<const float*>(p)); }
		static inline void Deja3(uint8_t* p, __m128 v) { _mm_storel_pi(reinterpret_cast<__m64*>(p), v); Deja<uint32_t>(p + 8, static_cast<uint32_t>(_mm_extract_epi32(Ent(v), 2))); }

		// SumaFpu of four at a time: the mask of the operand with the smaller exponent, n less, is -(2^(n-1)); 25 or more: nothing of it counts.
		static inline __m128 Suma4(__m128 a, __m128 b)
		{
			const __m128i expo = _mm_set1_epi32(0x7f800000), d = _mm_sub_epi32(_mm_and_si128(Ent(a), expo), _mm_and_si128(Ent(b), expo));
			const __m128i n = _mm_abs_epi32(d), a_menor = _mm_srai_epi32(d, 31);
			__m128i m = _mm_cvttps_epi32(Flo(_mm_add_epi32(_mm_max_epi32(n, _mm_set1_epi32(0x00800000)), _mm_set1_epi32(static_cast<int>(0xbf000000u)))));
			m = _mm_andnot_si128(_mm_cmpgt_epi32(n, _mm_set1_epi32(24 << 23)), m);
			return _mm_add_ps(Flo(_mm_andnot_si128(_mm_andnot_si128(m, a_menor), Ent(a))), Flo(_mm_and_si128(_mm_or_si128(m, a_menor), Ent(b))));
		}
		static inline __m128 Resta4(__m128 a, __m128 b) { return Suma4(a, Menos(b)); }
		static inline __m128 Resta1(__m128 a, __m128 b) { return SumaFpu(a, b, true); }
		// Of three coordinates: y's product, x's and z's, one after the other.
		static inline __m128 Punto(__m128 a, __m128 b)
		{
			const __m128 p = _mm_mul_ps(a, b);
			return SumaFpu(SumaFpu(En<1>(p), p), En<2>(p));
		}
		static inline __m128 Largo2(__m128 v) // all of one sign: the masks change nothing
		{
			const __m128 p = _mm_mul_ps(v, v);
			return _mm_add_ss(_mm_add_ss(p, En<1>(p)), En<2>(p));
		}
		// div.s and sqrt.s: to the nearest, and the EE's thread truncates.
		struct AlMasCercano
		{
			const unsigned antes = _mm_getcsr();
			AlMasCercano() { _mm_setcsr(antes & ~0x6000u); }
			~AlMasCercano() { _mm_setcsr(antes); }
		};
		static inline __m128 Divide(__m128 a, __m128 b)
		{
			const __m128i expo = _mm_set1_epi32(0x7f800000);
			__m128 x = a, y = b;
			{
				const AlMasCercano modo;
				asm volatile("" : "+x"(x), "+x"(y)); // the division stays between the two changes of mode
				x = _mm_div_ps(x, y);
				asm volatile("" : "+x"(x));
			}
			const __m128 no_cabe = Flo(_mm_cmpeq_epi32(_mm_and_si128(Ent(x), expo), expo)); // by zero, or too large: the largest one
			return _mm_blendv_ps(x, _mm_or_ps(_mm_and_ps(_mm_xor_ps(a, b), Flo(_mm_set1_epi32(INT32_MIN))), Flo(_mm_set1_epi32(MAXIMO))), no_cabe);
		}
		static inline __m128 Raiz(__m128 v)
		{
			const AlMasCercano modo;
			v = Sin(v);
			asm volatile("" : "+x"(v));
			v = _mm_sqrt_ss(v);
			asm volatile("" : "+x"(v));
			return v;
		}
		// To length 1 (rsqrt.s truncates; of zero: the largest number).
		static inline __m128 Norma(__m128 v)
		{
			const __m128 largo2 = Largo2(v);
			const __m128 r = _mm_ucomieq_ss(largo2, _mm_setzero_ps()) ? Flo(_mm_cvtsi32_si128(MAXIMO)) : _mm_div_ss(Uno(1.0f), _mm_sqrt_ss(largo2));
			return _mm_mul_ps(v, En<0>(r));
		}

		struct Bola
		{
			__m128 centro, via; // x y z and the radius; where it goes, as it came
			float radio, via2; // via2: the length of the way, squared
			__m128 c[3], v[3], c_max; // each coordinate four times; the center's largest one
			__m128 d; // the way with length 1, where the game's own numbers are needed
			bool hay_d = false;

			Bola(__m128 centro_, __m128 via_, float via2_) : centro(centro_), via(via_), radio(_mm_cvtss_f32(En<3>(centro_))), via2(via2_) {}
			void Reparte()
			{
				c[0] = En<0>(centro); c[1] = En<1>(centro); c[2] = En<2>(centro);
				v[0] = En<0>(via); v[1] = En<1>(via); v[2] = En<2>(via);
				c_max = Flo(_mm_max_epi32(_mm_max_epi32(Ent(Sin(c[0])), Ent(Sin(c[1]))), Ent(Sin(c[2]))));
			}
			__m128 D()
			{
				if (!hay_d)
				{
					d = Norma(via);
					hay_d = true;
				}
				return d;
			}
		};

		struct Forma // a triangle or a face: x, y and z of its corners (of a triangle, the first one again at the end)
		{
			__m128 x, y, z;
			__m128 grande; // each corner's largest coordinate, or the center's if larger
			bool Mide(const Bola& b) // false: a number too large, or none
			{
				const __m128i m = _mm_max_epi32(_mm_max_epi32(Ent(Sin(x)), Ent(Sin(y))), _mm_max_epi32(Ent(Sin(z)), Ent(b.c_max)));
				grande = Flo(m);
				return _mm_movemask_ps(Flo(_mm_cmpgt_epi32(_mm_set1_epi32(MILLON), m))) == 15;
			}
		};

		struct Toque
		{
			int cual;
			uint32_t ciclos;
			__m128 t, normal, punto;
		};

		static inline __m128 Punto4(const __m128* a, const __m128* b) { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(a[0], b[0]), _mm_mul_ps(a[1], b[1])), _mm_mul_ps(a[2], b[2])); }
		static inline __m128 Sigue(__m128 v) { return _mm_shuffle_ps(v, v, 0x39); } // of each corner, the next one's

		// The corners that the sphere's way surely misses, and the sides whose plane is surely before the sphere (fuera) or behind it (detras).
		static inline void Lejos(const Bola& b, const Forma& f, int& puntas, int& fuera, int& detras)
		{
			const __m128 w[3] = {_mm_sub_ps(f.x, b.c[0]), _mm_sub_ps(f.y, b.c[1]), _mm_sub_ps(f.z, b.c[2])}; // from the center
			const __m128 ww = Punto4(w, w), bw = Punto4(w, b.v), via2 = Los4(b.via2), r2 = Los4(b.radio * b.radio), uno = Los4(1.0f);
			const __m128 m = _mm_add_ps(f.grande, uno);
			// a corner: the distance from the center to its line, squared, against the radius
			const __m128 falla = _mm_mul_ps(_mm_mul_ps(Los4(GRANO), m), _mm_add_ps(_mm_mul_ps(Los4(64.0f), _mm_add_ps(_mm_add_ps(ww, r2), uno)), _mm_mul_ps(Los4(96.0f), m)));
			puntas = _mm_movemask_ps(_mm_cmplt_ps(_mm_mul_ps(bw, bw), _mm_mul_ps(via2, _mm_sub_ps(_mm_sub_ps(ww, r2), falla))));
			// a side: the plane's normal is n, not of length 1, and g / |n| the distance to it
			const __m128 l[3] = {_mm_sub_ps(f.x, Sigue(f.x)), _mm_sub_ps(f.y, Sigue(f.y)), _mm_sub_ps(f.z, Sigue(f.z))};
			const __m128 n[3] = {_mm_sub_ps(_mm_mul_ps(b.v[1], l[2]), _mm_mul_ps(b.v[2], l[1])), _mm_sub_ps(_mm_mul_ps(b.v[2], l[0]), _mm_mul_ps(b.v[0], l[2])), _mm_sub_ps(_mm_mul_ps(b.v[0], l[1]), _mm_mul_ps(b.v[1], l[0]))};
			const __m128 g = Punto4(n, w), nn = Punto4(n, n), ll = Punto4(l, l), m2 = _mm_max_ps(m, Sigue(m));
			const __m128 falla2 = _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(Los4(5.7e-8f), via2), _mm_mul_ps(m2, m2)), _mm_add_ps(_mm_add_ps(ll, ww), _mm_mul_ps(ll, ww))); // 27 (96 GRANO)^2
			const int lejos = _mm_movemask_ps(_mm_cmpgt_ps(_mm_mul_ps(g, g), _mm_add_ps(_mm_mul_ps(nn, _mm_mul_ps(r2, Los4(1.125f))), falla2))), menos = _mm_movemask_ps(g);
			fuera = lejos & ~menos;
			detras = lejos & menos;
		}

		// The sphere's lowest point where it gets to the face's plane, p: surely outside each of its triangles? What they cost, or 0 if it isn't sure.
		// n: the normal; g: the distance from the center to the plane, off by falla at most; dv: n along the way (under 0).
		static inline uint32_t Aparte(const Bola& b, const Forma& f, bool cuatro, __m128 n, float g, float falla, float dv, const uint32_t* coste)
		{
			const __m128 uno = Los4(1.0f), v0[3] = {En<0>(f.x), En<0>(f.y), En<0>(f.z)};
			const float t = (b.radio - g) / dv; // in ways: times its length
			const __m128 p4 = _mm_sub_ps(_mm_add_ps(b.centro, _mm_mul_ps(b.via, Los4(t))), _mm_mul_ps(n, Los4(b.radio)));
			const __m128 p[3] = {_mm_sub_ps(En<0>(p4), v0[0]), _mm_sub_ps(En<1>(p4), v0[1]), _mm_sub_ps(En<2>(p4), v0[2])};
			const __m128 e[3] = {_mm_sub_ps(f.x, v0[0]), _mm_sub_ps(f.y, v0[1]), _mm_sub_ps(f.z, v0[2])}, s[3] = {Sigue(e[0]), Sigue(e[1]), Sigue(e[2])};
			// from the first corner, in lanes 1 (and 2): u to a triangle's second one, w to its third one
			const __m128 uu = Punto4(e, e), ww = Sigue(uu), uw = Punto4(e, s), pu = Punto4(p, e), pw = Sigue(pu), pp = Punto4(p, p);
			const __m128 den = _mm_sub_ps(_mm_mul_ps(uw, uw), _mm_mul_ps(uu, ww)); // -4 times the area squared
			const __m128 sn = _mm_sub_ps(_mm_mul_ps(uw, pw), _mm_mul_ps(ww, pu)), tn = _mm_sub_ps(_mm_mul_ps(uw, pu), _mm_mul_ps(uu, pw));
			// p is off by at most: falla and the way's own, seen through how slanted it comes, k = 1 / the cosine
			const __m128 raices = _mm_sqrt_ps(_mm_insert_ps(_mm_max_ps(_mm_max_ps(uu, ww), pp), _mm_set_ss(b.via2), 0)); // lane 0: the way's length
			const float k = -_mm_cvtss_f32(raices) / dv;
			const __m128 m = _mm_add_ps(_mm_max_ps(f.grande, _mm_max_ps(Sigue(f.grande), En<0>(f.grande))), uno);
			const __m128 dp = _mm_add_ps(Los4(k * falla + 8.0f * GRANO * (2.0f * k * k * (g - b.radio) + b.radio)), _mm_mul_ps(Los4(8.0f * GRANO), m));
			const __m128 r2 = _mm_mul_ps(raices, raices), r3 = _mm_mul_ps(r2, raices);
			const __m128 off = _mm_mul_ps(_mm_mul_ps(r3, Los4(1.001f)), _mm_add_ps(_mm_mul_ps(Los4(64.0f * GRANO), _mm_add_ps(_mm_add_ps(raices, raices), m)), _mm_mul_ps(dp, Los4(4.0f))));
			const __m128 off2 = _mm_add_ps(off, off), bien = _mm_cmplt_ps(den, Menos(off));
			const int plana = _mm_movemask_ps(bien);
			const int c[4] = {_mm_movemask_ps(_mm_cmpgt_ps(sn, off)), _mm_movemask_ps(_mm_cmplt_ps(sn, _mm_sub_ps(den, off2))), _mm_movemask_ps(_mm_cmpgt_ps(tn, off)),
				_mm_movemask_ps(_mm_cmplt_ps(_mm_add_ps(sn, tn), _mm_sub_ps(den, _mm_add_ps(off2, off))))};
			uint32_t total = coste[C_FRENTE];
			for (int tri = 1; tri <= (cuatro ? 2 : 1); tri++)
			{
				const int bit = 1 << tri;
				int k_ = 0;
				while (k_ < 4 && !(c[k_] & bit))
					k_++;
				if (k_ == 4 || !(plana & bit))
					return 0;
				total += coste[C_T1 + k_];
			}
			return total;
		}

		// p in the triangle, as the game asks it.
		static inline bool EnTriangulo(__m128 v0, __m128 v1, __m128 v2, __m128 p, const uint32_t* coste, uint32_t& ciclos)
		{
			const __m128 u = Resta4(v1, v0), w = Resta4(v2, v0), q = Resta4(p, v0), uno = Uno(1.0f), cero = _mm_setzero_ps();
			const __m128 uu = Largo2(u), uw = Punto(u, w), ww = Largo2(w), pu = Punto(q, u), pw = Punto(q, w);
			const __m128 inv = Divide(uno, Resta1(_mm_mul_ss(uw, uw), _mm_mul_ss(uu, ww)));
			const __m128 s = _mm_mul_ss(inv, Resta1(_mm_mul_ss(uw, pw), _mm_mul_ss(ww, pu)));
			if (_mm_ucomilt_ss(s, cero)) { ciclos += coste[C_T1]; return false; }
			if (!_mm_ucomile_ss(s, uno)) { ciclos += coste[C_T2]; return false; }
			const __m128 t = _mm_mul_ss(inv, Resta1(_mm_mul_ss(uw, pu), _mm_mul_ss(uu, pw)));
			if (_mm_ucomilt_ss(t, cero)) { ciclos += coste[C_T3]; return false; }
			const bool dentro = _mm_ucomile_ss(SumaFpu(s, t), uno);
			ciclos += coste[dentro ? C_DENTRO : C_T4];
			return dentro;
		}

		// What isn't surely far, with the game's own numbers. frente: the face too. puntas, lados: the corners and the sides to look at.
		__attribute__((noinline)) static void Fino(Bola& b, const Forma& f, bool cuatro, __m128 n, __m128 dist, bool frente, int puntas, int lados, const uint32_t* coste, Toque& s)
		{
			const int N = cuatro ? 4 : 3;
			const __m128 cero = _mm_setzero_ps(), r = En<3>(b.centro), c = b.centro, d = b.D(), c0 = _mm_add_ps(c, cero);
			__m128 v[4] = {f.x, f.y, f.z, cero};
			_MM_TRANSPOSE4_PS(v[0], v[1], v[2], v[3]);
			__m128 mejor = _mm_castsi128_ps(_mm_cvtsi32_si128(MAXIMO)), normal = cero, punto = cero;
			uint32_t ciclos = s.ciclos;
			int cual = NADA;
			if (frente)
			{
				ciclos += coste[C_FRENTE];
				const __m128 t = Divide(Menos(Resta1(dist, r)), Punto(n, d));
				const __m128 p = Suma4(_mm_add_ps(Suma4(c0, _mm_mul_ps(En<0>(t), d)), cero), _mm_mul_ps(Menos(En<0>(r)), n));
				if ((EnTriangulo(v[0], v[1], v[2], p, coste, ciclos) || (cuatro && EnTriangulo(v[0], v[2], v[3], p, coste, ciclos))) && _mm_ucomilt_ss(t, mejor))
				{
					mejor = t;
					normal = n;
					punto = p;
					cual = CARA;
					ciclos += coste[C_CARA];
				}
			}
			for (int i = 0; i < N; i++) // the line back from each corner against the sphere
			{
				if (!(puntas & (1 << i)))
					continue;
				const __m128 p = v[i], l = Resta4(Resta4(p, d), p), w = Resta4(p, c), dos = Uno(2.0f);
				const __m128 a = Largo2(l), medio = _mm_mul_ss(dos, Punto(l, w)), cc = _mm_mul_ps(c, c), pp = _mm_mul_ps(p, p);
				__m128 k = _mm_add_ss(_mm_add_ss(_mm_add_ss(En<1>(cc), cc), En<2>(cc)), pp);
				k = _mm_add_ss(_mm_add_ss(k, En<1>(pp)), En<2>(pp));
				k = Resta1(Resta1(k, _mm_mul_ss(dos, Punto(c, p))), _mm_mul_ss(r, r));
				const __m128 disc = Resta1(_mm_mul_ss(medio, medio), _mm_mul_ss(_mm_mul_ss(Uno(4.0f), a), k));
				if (_mm_ucomilt_ss(disc, cero))
					continue;
				const __m128 menos = Menos(medio), dos_a = En<0>(_mm_mul_ss(dos, a));
				__m128 t;
				if (_mm_ucomieq_ss(disc, cero)) // it only grazes it
				{
					t = Divide(menos, dos_a);
					ciclos += coste[C_P_UNA];
				}
				else
				{
					const __m128 raiz = Raiz(disc), dos_t = Divide(_mm_unpacklo_ps(SumaFpu(menos, raiz), Resta1(menos, raiz)), dos_a), otro = En<1>(dos_t);
					t = _mm_ucomilt_ss(otro, dos_t) ? otro : dos_t;
				}
				if (_mm_ucomilt_ss(t, cero)) { ciclos += coste[C_P_ANTES]; continue; }
				if (!_mm_ucomilt_ss(t, mejor)) { ciclos += coste[C_P_LEJOS]; continue; }
				mejor = t;
				normal = Resta4(c, Suma4(_mm_add_ps(p, cero), _mm_mul_ps(En<0>(t), l)));
				punto = p;
				cual = PUNTA;
				ciclos += coste[C_P_MEJOR];
			}
			for (int i = 0; i < N; i++)
			{
				if (!(lados & (1 << i)))
					continue;
				const __m128 a = v[i], q = v[i + 1 == N ? 0 : i + 1], u = Resta4(a, q), w = Resta4(Resta4(q, d), q);
				const __m128 pl = Norma(Resta4(_mm_mul_ps(_mm_shuffle_ps(w, w, 0xc9), _mm_shuffle_ps(u, u, 0xd2)), _mm_mul_ps(_mm_shuffle_ps(w, w, 0xd2), _mm_shuffle_ps(u, u, 0xc9)))); // the plane of the side and the way
				const __m128 di = SumaFpu(Menos(Punto(a, pl)), Punto(pl, c));
				if (!_mm_ucomile_ss(di, r))
					continue;
				if (_mm_ucomilt_ss(di, Menos(r))) { ciclos += coste[C_DETRAS]; continue; }
				const __m128 rr = Raiz(Resta1(_mm_add_ss(_mm_mul_ss(r, r), cero), _mm_mul_ss(di, di))); // its circle's radius there, around o
				const __m128 o = Resta4(c0, _mm_mul_ps(pl, En<0>(di))), l = Resta4(q, a), al = _mm_mul_ps(Resta4(o, a), l);
				const __m128 cerca = Divide(SumaFpu(SumaFpu(al, En<1>(al)), En<2>(al)), Largo2(l)); // along the side, the nearest to o
				const __m128 m = Norma(Resta4(Suma4(a, _mm_mul_ps(En<0>(cerca), l)), o));
				const __m128 p = Suma4(_mm_add_ps(o, cero), _mm_mul_ps(En<0>(rr), m)), paso = Resta4(Suma4(p, d), p), pa = Resta4(p, a), au = Resta4(a, q);
				const __m128 abs = Sin(pl);
				const auto cruza = [&](__m128 pa_i, __m128 pa_j, __m128 u_i, __m128 u_j, __m128 x_i, __m128 x_j, __m128& num) { // without the coordinate where the plane is most square on
					num = Resta1(_mm_add_ss(_mm_mul_ss(u_i, pa_j), _mm_setzero_ps()), _mm_mul_ss(u_j, pa_i));
					return Resta1(_mm_mul_ss(u_j, x_i), _mm_mul_ss(u_i, x_j));
				};
				__m128 num, den;
				if (!_mm_ucomile_ss(abs, En<1>(abs)) && !_mm_ucomile_ss(abs, En<2>(abs)))
					den = cruza(En<1>(pa), En<2>(pa), En<1>(au), En<2>(au), En<1>(paso), En<2>(paso), num);
				else if (_mm_ucomile_ss(En<1>(abs), En<2>(abs)))
					den = cruza(pa, En<1>(pa), au, En<1>(au), paso, En<1>(paso), num);
				else
					den = cruza(pa, En<2>(pa), au, En<2>(au), paso, En<2>(paso), num);
				if (_mm_ucomieq_ss(den, cero)) { ciclos += coste[C_L_PARALELO]; continue; }
				const __m128 t = Divide(num, den);
				if (_mm_ucomilt_ss(t, cero)) { ciclos += coste[C_L_ANTES]; continue; }
				const __m128 h = Suma4(_mm_add_ps(p, cero), _mm_mul_ps(En<0>(t), d));
				if (!_mm_ucomile_ss(Punto(Resta4(a, h), Resta4(q, h)), cero)) { ciclos += coste[C_L_FUERA]; continue; } // past an end
				if (!_mm_ucomile_ss(t, mejor)) { ciclos += coste[C_L_LEJOS]; continue; }
				mejor = t;
				normal = Resta4(c, p);
				punto = h;
				cual = LADO;
				ciclos += coste[C_L_MEJOR];
			}
			if (cual != NADA)
			{
				normal = Norma(normal);
				ciclos += coste[C_TOCA];
			}
			s.cual = cual;
			s.ciclos = ciclos;
			s.t = mejor;
			s.normal = normal;
			s.punto = punto;
		}

		// 1: over it, 0: not, -1: not sure.
		static inline int Pasa(float v, float limite, float falla) { return v > limite + falla ? 1 : v < limite - falla ? 0 : -1; }

		static inline bool EnRam(uint32_t todas, uint32_t con_16) { return ((todas | con_16) & 0xfe000000u) == 0; }
		// 16 bytes or more between each of these four and each of those four.
		static inline __m128i Aparta(__m128i salidas, uint32_t entrada) { return _mm_abs_epi32(_mm_sub_epi32(salidas, _mm_set1_epi32(static_cast<int>(entrada)))); }
		static inline bool Lejos16(__m128i menor) { return _mm_movemask_epi8(_mm_cmpgt_epi32(_mm_set1_epi32(16), menor)) == 0; }
		// None of these four is where the game's code keeps its own things, below the stack.
		static inline bool FueraDePila(__m128i cuatro, uint32_t pila) { return _mm_testz_si128(_mm_cmpeq_epi32(_mm_srli_epi32(_mm_sub_epi32(cuatro, _mm_set1_epi32(static_cast<int>(pila - 1024))), 10), _mm_setzero_si128()), _mm_set1_epi32(-1)); }
		// The four outputs (4, 12, 12 and 1 bytes) don't share a byte.
		static inline bool Disjuntas(uint32_t a, uint32_t de_a, uint32_t b, uint32_t de_b) { return a - b + (de_a - 1) >= de_a + de_b - 1; }
		static inline bool SinPisar(uint32_t a, uint32_t de_a, uint32_t t, uint32_t n, uint32_t p, uint32_t cara)
		{
			return Disjuntas(a, de_a, t, 4) && Disjuntas(a, de_a, n, 12) && Disjuntas(a, de_a, p, 12) && Disjuntas(cara, 1, a, de_a);
		}
		static inline bool Separadas(uint32_t t, uint32_t n, uint32_t p, uint32_t cara)
		{
			return Disjuntas(t, 4, n, 12) && Disjuntas(t, 4, p, 12) && Disjuntas(n, 12, p, 12) && Disjuntas(cara, 1, t, 4) && Disjuntas(cara, 1, n, 12) && Disjuntas(cara, 1, p, 12);
		}
		static inline bool Numeros(const Maquina& m, const Datos& d, uint32_t g) // the game's two numbers are the ones known here: -0.001 and the largest float
		{
			const uint32_t uno = g + d.dir[TOPE_DE_FRENTE], otro = g + d.dir[LEJISIMOS];
			return EnRam(uno | otro, (uno + 16) | (otro + 16)) && Lee<uint32_t>(m.ram + uno) == 0xba83126f && Lee<uint32_t>(m.ram + otro) == MAXIMO;
		}
	} // namespace esfera

	inline constexpr uint32_t TRIANGULO_1 = 0x27bdfe40u, TRIANGULO_2 = 0xffbf00a0u, CAJA_1 = 0x27bdfef0u, CAJA_2 = 0xffbf0090u;

	namespace esfera
	{
		// The functions that both use: the ones to length 1, a plane by a point, a point in a triangle, a line and a sphere, a side's plane, the
		// nearest point of a line and the crossing of two lines in a plane.
		struct Piezas
		{
			uint32_t norma, plano, tri, punta, corte, cerca, cruce, cerca2;
			bool Son(const Codigo& c)
			{
				Firma x;
				if (!c.es(norma, 20, 0xb8f20d22ec9537b5ull, x) || !c.es(plano, 36, 0x10dfc24e14e3b5dcull, x) || x.dir[0] != norma || !c.es(tri, 69, 0xe89faba08651d4a5ull, x) ||
					!c.es(punta, 99, 0xc28cac0fd9c9c29dull, x) || !c.es(corte, 57, 0xc72df21a0a50d4c9ull, x) || x.dir[0] != norma || !c.es(cruce, 32, 0xfc9bc8761a029354ull, x) ||
					!c.es(cerca, 11, 0xe2b44aafea47bbb3ull, x))
					return false;
				cerca2 = x.dir[0];
				return c.es(cerca2, 78, 0xc654645cf86dca90ull, x);
			}
			uint32_t Norma(const Codigo& c) const { return c.coste(norma, 0, 19); }
			uint32_t Plano(const Codigo& c) const { return c.coste(plano, 0, 13) + Norma(c) + c.coste(plano, 14, 35); }
			uint32_t Corte(const Codigo& c) const { return c.coste(corte, 0, 34) + Norma(c) + c.coste(corte, 35, 56); }
			uint32_t PuntaNo(const Codigo& c) const { return c.coste(punta, 0, 45) + c.coste(punta, 46, 47) + c.coste(punta, 97, 98); }
			uint32_t PuntaSi(const Codigo& c) const { return c.coste(punta, 0, 45) + c.coste(punta, 48, 50) + c.coste(punta, 67, 68) + c.coste(punta, 69, 72) + c.coste(punta, 73, 84) + c.coste(punta, 85, 98); }
			uint32_t PuntaUna(const Codigo& c) const { return c.coste(punta, 0, 45) + c.coste(punta, 48, 50) + c.coste(punta, 51, 52) + c.coste(punta, 53, 54) + c.coste(punta, 55, 56) + c.coste(punta, 57, 66) + c.coste(punta, 96, 98); }
			uint32_t Cerca(const Codigo& c) const { return c.coste(cerca, 0, 3) + c.coste(cerca2, 0, 40) + c.coste(cerca2, 41, 49) + c.coste(cerca2, 50, 70) + c.coste(cerca, 4, 10); }
			uint32_t Paralelo(const Codigo& c) const { return c.coste(cruce, 0, 17) + c.coste(cruce, 18, 19) + c.coste(cruce, 30, 31); }
			uint32_t Cruce(const Codigo& c) const { return c.coste(cruce, 0, 17) + c.coste(cruce, 20, 21) + c.coste(cruce, 22, 31); }
			void Triangulo(const Codigo& c, uint32_t* coste) const // each way out
			{
				const uint32_t sale = c.coste(tri, 67, 68), uno = c.coste(tri, 0, 49), dos = c.coste(tri, 50, 52), tres = c.coste(tri, 56, 61), cuatro = c.coste(tri, 62, 65);
				coste[C_T1] = uno + sale;
				coste[C_T2] = uno + dos + c.coste(tri, 53, 55) + sale;
				coste[C_T3] = uno + dos + tres + sale;
				coste[C_T4] = uno + dos + tres + cuatro + c.coste(tri, 66, 66) + sale;
				coste[C_DENTRO] = uno + dos + tres + cuatro + sale;
			}
		};
	} // namespace esfera

	inline bool EsTriangulo(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace esfera;
		Firma s;
		if (!c.es(pc, 478, 0x49f797d10899a90aull, s) || s.n != 12)
			return false;
		Piezas z{s.dir[0], s.dir[2], s.dir[4], s.dir[6], s.dir[7], s.dir[8], s.dir[10]};
		if (s.dir[9] != z.norma || s.dir[11] != z.norma || s.dir[5] != s.dir[3] || !z.Son(c))
			return false;
		d.dir[TOPE_DE_FRENTE] = s.dir[1];
		d.dir[LEJISIMOS] = s.dir[3];
		const uint32_t norma = z.Norma(c), sale = c.coste(pc, 464, 477), entra = c.coste(pc, 0, 27) + norma + c.coste(pc, 28, 40), plano = c.coste(pc, 43, 45) + z.Plano(c) + c.coste(pc, 46, 62);
		d.coste[C_ESPALDAS] = entra + c.coste(pc, 41, 42) + sale;
		d.coste[C_PASADA] = entra + plano + c.coste(pc, 63, 64) + sale;
		d.coste[C_NADA] = entra + plano + c.coste(pc, 65, 69) + c.coste(pc, 133, 134) + 3 * (c.coste(pc, 135, 164) + z.PuntaNo(c) + c.coste(pc, 165, 167) + c.coste(pc, 218, 220)) + c.coste(pc, 221, 222) +
			3 * (c.coste(pc, 223, 233) + c.coste(pc, 235, 260) + z.Corte(c) + c.coste(pc, 261, 276) + c.coste(pc, 454, 456)) + c.coste(pc, 234, 234) + c.coste(pc, 457, 459) + c.coste(pc, 463, 477);
		const uint32_t otra = c.coste(pc, 453, 453), cerca = c.coste(pc, 277, 280);
		d.coste[C_DETRAS] = cerca + otra;
		d.coste[C_FRENTE] = c.coste(pc, 70, 84) + c.coste(pc, 85, 110) + c.coste(pc, 111, 112);
		z.Triangulo(c, d.coste);
		d.coste[C_CARA] = c.coste(pc, 113, 116) + c.coste(pc, 117, 132);
		const uint32_t punta = z.PuntaSi(c) - z.PuntaNo(c) + c.coste(pc, 168, 172) + c.coste(pc, 173, 178);
		d.coste[C_P_UNA] = z.PuntaUna(c) - z.PuntaSi(c); // less
		d.coste[C_P_ANTES] = punta + c.coste(pc, 217, 217);
		d.coste[C_P_LEJOS] = punta + c.coste(pc, 179, 182) + c.coste(pc, 217, 217);
		d.coste[C_P_MEJOR] = punta + c.coste(pc, 179, 182) + c.coste(pc, 183, 217);
		const uint32_t circulo = cerca + c.coste(pc, 281, 303) + z.Cerca(c) + c.coste(pc, 304, 317) + norma + c.coste(pc, 318, 345) + c.coste(pc, 352, 354) + c.coste(pc, 358, 394) + c.coste(pc, 395, 397), lado = circulo + z.Cruce(c) + c.coste(pc, 398, 403);
		d.coste[C_L_PARALELO] = circulo + z.Paralelo(c) + otra;
		d.coste[C_L_ANTES] = lado + otra;
		d.coste[C_L_FUERA] = lado + c.coste(pc, 404, 433) + otra;
		d.coste[C_L_LEJOS] = lado + c.coste(pc, 404, 433) + c.coste(pc, 434, 437) + otra;
		d.coste[C_L_MEJOR] = lado + c.coste(pc, 404, 433) + c.coste(pc, 434, 437) + c.coste(pc, 438, 453);
		d.coste[C_TOCA] = c.coste(pc, 460, 461) + norma + c.coste(pc, 462, 462);
		return true;
	}

	// a0: where the three corners are; a1: its normal; a2: the sphere, with its radius; a3: the way. Out, in t0-t3: how far, the normal and the point
	// where it touches, and whether it was the face. v0: it touches.
	inline uint32_t HazTriangulo(Maquina& m, const Datos& d)
	{
		using namespace esfera;
		const uint32_t tabla = U(m, a0), dn = U(m, a1), db = U(m, a2), dv = U(m, a3);
		if (!Numeros(m, d, U(m, gp)) || !EnRam(tabla | dn | db | dv, (tabla + 16) | (dn + 16) | (db + 16) | (dv + 16)))
			return 0;
		const uint32_t p0 = Lee<uint32_t>(m.ram + tabla), p1 = Lee<uint32_t>(m.ram + tabla + 4), p2 = Lee<uint32_t>(m.ram + tabla + 8);
		if (!EnRam(p0 | p1 | p2, (p0 + 16) | (p1 + 16) | (p2 + 16)) || !FueraDePila(_mm_setr_epi32(static_cast<int>(tabla), static_cast<int>(dn), static_cast<int>(db), static_cast<int>(dv)), U(m, sp)) || !FueraDePila(_mm_setr_epi32(static_cast<int>(p0), static_cast<int>(p1), static_cast<int>(p2), static_cast<int>(p2)), U(m, sp)))
			return 0;
		const __m128 n = Trae(m.ram + dn), via = Trae(m.ram + dv), centro = Trae(m.ram + db), v0_ = Trae(m.ram + p0);
		// four sums at once: the normal along the way, the way's length and the normal's, squared, and the distance from the corner to the center
		__m128 s0 = _mm_mul_ps(n, via), s1 = _mm_mul_ps(via, via), s2 = _mm_mul_ps(n, n), s3 = _mm_mul_ps(n, _mm_sub_ps(centro, v0_));
		_MM_TRANSPOSE4_PS(s0, s1, s2, s3);
		alignas(16) float s[4];
		_mm_store_ps(s, _mm_add_ps(_mm_add_ps(s0, s1), s2));
		const float dv_n = s[0], via2 = s[1], n2 = s[2], g = s[3];
		if (!(via2 > 9.1e-13f && via2 < 1.0e12f && n2 < 4.0f)) // 2^-40
			return 0;
		Bola b(centro, via, via2);
		const auto acaba = [&m](uint32_t v, uint32_t ciclos) { Pon(m, v0, v); m.ciclos = ciclos; return 1u; };
		// its back: the normal along the way (of length 1) over -0.001
		if (const float cuadrado = dv_n * (dv_n < 0.0f ? -dv_n : dv_n); cuadrado > -0.9e-6f * via2)
			return acaba(0, d.coste[C_ESPALDAS]);
		else if (!(cuadrado < -1.1e-6f * via2) && !_mm_ucomile_ss(Punto(n, b.D()), Uno(-0.001f)))
			return acaba(0, d.coste[C_ESPALDAS]);
		if (!(n2 > 1.0f - 7.6e-6f && n2 < 1.0f + 7.6e-6f) || Bits(En<3>(centro)) >= MILLON) // 2^-17
			return 0;
		b.Reparte();
		const __m128 v1_ = Trae(m.ram + p1), v2_ = Trae(m.ram + p2), xy01 = _mm_unpacklo_ps(v0_, v1_), z01 = _mm_unpackhi_ps(v0_, v1_), xy20 = _mm_unpacklo_ps(v2_, v0_), z20 = _mm_unpackhi_ps(v2_, v0_);
		Forma f{_mm_movelh_ps(xy01, xy20), _mm_movehl_ps(xy20, xy01), _mm_movelh_ps(z01, z20)};
		if (!f.Mide(b))
			return 0;
		const float falla = 48.0f * GRANO * (_mm_cvtss_f32(f.grande) + 1.0f) + (g < 0.0f ? -g : g) * 7.6e-6f, r = b.radio;
		__m128 dist = _mm_setzero_ps();
		bool hay_dist = false;
		const auto exacta = [&] {
			if (hay_dist)
				return;
			const __m128 pl = Norma(n);
			dist = SumaFpu(Menos(Punto(v0_, pl)), Punto(pl, centro));
			hay_dist = true;
		};
		int antes = Pasa(-g, r, falla); // it's already behind the plane
		if (antes < 0)
			exacta(), antes = _mm_ucomilt_ss(dist, Menos(Uno(r)));
		if (antes)
			return acaba(0, d.coste[C_PASADA]);
		const uint32_t o_t = U(m, t0), o_n = U(m, t1), o_p = U(m, t2), o_c = U(m, t3);
		if (!EnRam(o_t | o_n | o_p | o_c, (o_t + 16) | (o_n + 16) | (o_p + 16) | (o_c + 16)))
			return 0;
		const __m128i sal = _mm_setr_epi32(static_cast<int>(o_t), static_cast<int>(o_n), static_cast<int>(o_p), static_cast<int>(o_c));
		if (!Lejos16(_mm_min_epi32(_mm_min_epi32(_mm_min_epi32(Aparta(sal, tabla), Aparta(sal, dn)), _mm_min_epi32(Aparta(sal, db), Aparta(sal, dv))), _mm_min_epi32(_mm_min_epi32(Aparta(sal, p0), Aparta(sal, p1)), Aparta(sal, p2)))) || !Separadas(o_t, o_n, o_p, o_c) || !FueraDePila(sal, U(m, sp)))
			return 0;
		Toque q;
		q.cual = NADA;
		q.ciclos = d.coste[C_NADA];
		q.t = _mm_castsi128_ps(_mm_cvtsi32_si128(MAXIMO));
		int puntas, fuera, detras;
		Lejos(b, f, puntas, fuera, detras);
		detras &= 7;
		q.ciclos += static_cast<uint32_t>(__builtin_popcount(detras)) * d.coste[C_DETRAS];
		puntas = ~puntas & 7;
		const int lados = ~(fuera | detras) & 7;
		int frente = Pasa(g, r, falla);
		if (frente == 1)
			if (const uint32_t cuesta = Aparte(b, f, false, n, g, falla, dv_n, d.coste))
				q.ciclos += cuesta, frente = 0;
		if (frente | puntas | lados)
		{
			if (frente)
				exacta(), frente = !_mm_ucomile_ss(dist, Uno(r));
			Fino(b, f, false, n, dist, frente != 0, puntas, lados, d.coste, q);
		}
		_mm_store_ss(reinterpret_cast<float*>(m.ram + o_t), q.t);
		if (q.cual != NADA)
		{
			Deja3(m.ram + o_n, q.normal);
			Deja3(m.ram + o_p, q.punto);
			m.ram[o_c] = q.cual == CARA;
		}
		return acaba(q.cual != NADA, q.ciclos);
	}

	inline bool EsCaja(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace esfera;
		Firma x, s, q;
		if (!c.es(pc, 239, 0xda4ceca5b37cb6a0ull, x) || x.n != 3)
			return false;
		const uint32_t cara = x.dir[2];
		if (!c.es(cara, 475, 0xcb3c0fdc816603a6ull, s) || s.n != 12 || !c.es(s.dir[4], 39, 0xc6f53f66819b2b35ull, q))
			return false;
		const uint32_t cuatro = s.dir[4];
		Piezas z{s.dir[0], s.dir[3], q.dir[0], s.dir[6], s.dir[7], s.dir[8], s.dir[10]};
		if (s.dir[9] != z.norma || s.dir[11] != z.norma || s.dir[5] != s.dir[2] || x.dir[0] != s.dir[2] || (x.dir[1] & 3) || !z.Son(c))
			return false;
		d.dir[TOPE_DE_FRENTE] = s.dir[1];
		d.dir[LEJISIMOS] = s.dir[2];
		d.dir[CASOS] = x.dir[1];
		const uint32_t norma = z.Norma(c), sale = c.coste(cara, 460, 474), entra = c.coste(cara, 0, 28) + norma + c.coste(cara, 29, 41), plano = c.coste(cara, 44, 49) + z.Plano(c) + c.coste(cara, 50, 66);
		d.coste[C_ESPALDAS] = entra + c.coste(cara, 42, 43) + sale;
		d.coste[C_PASADA] = entra + plano + c.coste(cara, 67, 68) + sale;
		d.coste[C_NADA] = entra + plano + c.coste(cara, 69, 71) + c.coste(cara, 131, 131) + 4 * (c.coste(cara, 132, 165) + z.PuntaNo(c) + c.coste(cara, 166, 168) + c.coste(cara, 212, 214)) + c.coste(cara, 215, 216) +
			4 * (c.coste(cara, 217, 228) + c.coste(cara, 230, 256) + z.Corte(c) + c.coste(cara, 257, 272) + c.coste(cara, 450, 452)) + c.coste(cara, 229, 229) + c.coste(cara, 453, 455) + c.coste(cara, 459, 474);
		const uint32_t otra = c.coste(cara, 449, 449), cerca = c.coste(cara, 273, 276);
		d.coste[C_DETRAS] = cerca + otra;
		const uint32_t mas = c.coste(cuatro, 27, 29), no_mas = c.coste(cuatro, 30, 37);
		d.coste[C_FRENTE] = c.coste(cara, 72, 86) + c.coste(cara, 87, 107) + c.coste(cuatro, 0, 10) + mas + no_mas + c.coste(cara, 108, 109) + c.coste(cara, 130, 130);
		z.Triangulo(c, d.coste);
		for (int k = C_T1; k <= C_T4; k++)
			d.coste[k] += c.coste(cuatro, 11, 22) + c.coste(cuatro, 23, 24) + mas;
		d.coste[C_DENTRO] += c.coste(cuatro, 11, 22) + c.coste(cuatro, 23, 26) + c.coste(cuatro, 31, 37) - no_mas;
		d.coste[C_CARA] = c.coste(cara, 110, 113) + c.coste(cara, 114, 129);
		const uint32_t punta = z.PuntaSi(c) - z.PuntaNo(c) + c.coste(cara, 169, 173) + c.coste(cara, 174, 179);
		d.coste[C_P_UNA] = z.PuntaUna(c) - z.PuntaSi(c); // less
		d.coste[C_P_ANTES] = punta + c.coste(cara, 211, 211);
		d.coste[C_P_LEJOS] = punta + c.coste(cara, 180, 183) + c.coste(cara, 211, 211);
		d.coste[C_P_MEJOR] = punta + c.coste(cara, 180, 183) + c.coste(cara, 184, 211);
		const uint32_t circulo = cerca + c.coste(cara, 277, 299) + z.Cerca(c) + c.coste(cara, 300, 313) + norma + c.coste(cara, 314, 341) + c.coste(cara, 348, 350) + c.coste(cara, 354, 390) + c.coste(cara, 391, 393), lado = circulo + z.Cruce(c) + c.coste(cara, 394, 399);
		d.coste[C_L_PARALELO] = circulo + z.Paralelo(c) + otra;
		d.coste[C_L_ANTES] = lado + otra;
		d.coste[C_L_FUERA] = lado + c.coste(cara, 400, 429) + otra;
		d.coste[C_L_LEJOS] = lado + c.coste(cara, 400, 429) + c.coste(cara, 430, 433) + otra;
		d.coste[C_L_MEJOR] = lado + c.coste(cara, 400, 429) + c.coste(cara, 430, 433) + c.coste(cara, 434, 449);
		d.coste[C_TOCA] = c.coste(cara, 456, 457) + norma + c.coste(cara, 458, 458);
		d.coste[C_CAJA] = c.coste(pc, 0, 45) + 6 * (c.coste(pc, 46, 47) + c.coste(pc, 48, 54) + c.coste(pc, 186, 194) + c.coste(pc, 195, 196) + c.coste(pc, 222, 224)) + c.coste(pc, 55, 76) + c.coste(pc, 77, 98) +
			c.coste(pc, 99, 120) + c.coste(pc, 121, 142) + c.coste(pc, 143, 164) + c.coste(pc, 165, 185) + c.coste(pc, 225, 237);
		d.coste[C_CAJA_NO] = c.coste(pc, 197, 201) + c.coste(pc, 221, 221);
		d.coste[C_CAJA_SI] = c.coste(pc, 197, 201) + c.coste(pc, 202, 221);
		return true;
	}

	// a0, a1: the box's lowest corner and its highest one; a2: the sphere; a3: the way. Out: as the other one, and the count that the word on the
	// stack points to goes up each time a face is the nearest so far. The game does the six faces from the start; here only the ones that look at the
	// sphere, and the three that share a direction are one subtraction.
	inline uint32_t HazCaja(Maquina& m, const Datos& d)
	{
		using namespace esfera;
		alignas(16) static constexpr uint32_t EJES[6][4] = {{0xbf800000u, 0, 0, 0}, {0, 0xbf800000u, 0, 0}, {0, 0, 0xbf800000u, 0}, {0x3f800000u, 0, 0, 0}, {0, 0x3f800000u, 0, 0}, {0, 0, 0x3f800000u, 0}};
		// of each face, from which corner (all bits: the highest one) are the x, y and z of its corners
		#define ALTO -1
		alignas(16) static constexpr int32_t DONDE[6][3][4] = {
			{{0, 0, 0, 0}, {ALTO, 0, 0, ALTO}, {ALTO, ALTO, 0, 0}},
			{{ALTO, 0, 0, ALTO}, {0, 0, 0, 0}, {ALTO, ALTO, 0, 0}},
			{{ALTO, 0, 0, ALTO}, {ALTO, ALTO, 0, 0}, {0, 0, 0, 0}},
			{{ALTO, ALTO, ALTO, ALTO}, {ALTO, 0, 0, ALTO}, {ALTO, ALTO, 0, 0}},
			{{ALTO, 0, 0, ALTO}, {ALTO, ALTO, ALTO, ALTO}, {ALTO, ALTO, 0, 0}},
			{{ALTO, 0, 0, ALTO}, {ALTO, ALTO, 0, 0}, {ALTO, ALTO, ALTO, ALTO}}};
		#undef ALTO
		const uint32_t d_min = U(m, a0), d_max = U(m, a1), db = U(m, a2), dv = U(m, a3), pila = U(m, sp), casos = d.dir[CASOS];
		const uint32_t o_t = U(m, t0), o_n = U(m, t1), o_p = U(m, t2), o_c = U(m, t3);
		if (!Numeros(m, d, U(m, gp)) || !EnRam(d_min | d_max | db | dv | pila | casos, (d_min + 16) | (d_max + 16) | (db + 16) | (dv + 16) | (pila + 16) | (casos + 32)) ||
			!EnRam(o_t | o_n | o_p | o_c, (o_t + 16) | (o_n + 16) | (o_p + 16) | (o_c + 16)))
			return 0;
		const uint32_t cuenta = Lee<uint32_t>(m.ram + pila);
		if (!EnRam(cuenta, cuenta + 16))
			return 0;
		// the game goes to each face by a table in its memory: it has to be the one of its code
		const __m128i saltos = _mm_add_epi32(_mm_set1_epi32(static_cast<int>(d.pc)), _mm_setr_epi32(55 * 4, 77 * 4, 99 * 4, 121 * 4));
		if (_mm_movemask_epi8(_mm_cmpeq_epi32(saltos, _mm_loadu_si128(reinterpret_cast<const __m128i*>(m.ram + casos)))) != 0xffff || Lee<uint32_t>(m.ram + casos + 16) != d.pc + 143 * 4 || Lee<uint32_t>(m.ram + casos + 20) != d.pc + 165 * 4)
			return 0;
		const __m128i sal = _mm_setr_epi32(static_cast<int>(o_t), static_cast<int>(o_n), static_cast<int>(o_p), static_cast<int>(o_c));
		if (!Lejos16(_mm_min_epi32(_mm_min_epi32(_mm_min_epi32(Aparta(sal, d_min), Aparta(sal, d_max)), _mm_min_epi32(Aparta(sal, db), Aparta(sal, dv))), Aparta(sal, pila))) || !Separadas(o_t, o_n, o_p, o_c) || !SinPisar(cuenta, 4, o_t, o_n, o_p, o_c) || !FueraDePila(sal, pila) ||
			!FueraDePila(_mm_setr_epi32(static_cast<int>(d_min), static_cast<int>(d_max), static_cast<int>(db), static_cast<int>(dv)), pila) || !FueraDePila(_mm_set1_epi32(static_cast<int>(cuenta)), pila) ||
			!Lejos16(_mm_abs_epi32(_mm_sub_epi32(_mm_set1_epi32(static_cast<int>(cuenta)), _mm_setr_epi32(static_cast<int>(d_min), static_cast<int>(d_max), static_cast<int>(db), static_cast<int>(dv))))) || !Lejos16(Aparta(_mm_cvtsi32_si128(static_cast<int>(cuenta)), pila)))
			return 0;
		const __m128 bajo = Trae(m.ram + d_min), alto = Trae(m.ram + d_max), centro = Trae(m.ram + db), via = Trae(m.ram + dv);
		const __m128 cuadrados = _mm_mul_ps(via, via);
		const float via2 = _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(cuadrados, En<1>(cuadrados)), En<2>(cuadrados)));
		if (!(via2 > 9.1e-13f && via2 < 1.0e12f) || Bits(En<3>(centro)) >= MILLON)
			return 0;
		if (_mm_movemask_ps(Flo(_mm_cmpgt_epi32(_mm_max_epi32(_mm_max_epi32(Ent(Sin(bajo)), Ent(Sin(alto))), Ent(Sin(centro))), _mm_set1_epi32(MILLON - 1)))) & 7)
			return 0;
		Bola b(centro, via, via2);
		// the faces that look at the sphere: against the way by more than 0.001 of it
		int miran = _mm_movemask_ps(_mm_cmpgt_ps(cuadrados, Los4(1.1e-6f * via2))) & 7;
		if (const int duda = _mm_movemask_ps(_mm_cmpgt_ps(cuadrados, Los4(0.9e-6f * via2))) & 7 & ~miran)
			miran |= duda & _mm_movemask_ps(_mm_cmple_ps(Los4(0.001f), Sin(b.D())));
		const int menos = _mm_movemask_ps(via); // it goes down that coordinate: the highest side looks at it
		const int caras = (miran & ~menos) | (miran & menos) << 3;
		uint32_t ciclos = d.coste[C_CAJA] + static_cast<uint32_t>(6 - __builtin_popcount(caras)) * d.coste[C_ESPALDAS];
		uint32_t mejor = MAXIMO, veces = 0;
		int cara = -1;
		__m128 normal = _mm_setzero_ps(), punto = normal;
		if (caras)
		{
			alignas(16) float dist[8];
			const __m128 r4 = En<3>(centro), a_bajo = Suma4(bajo, Menos(centro)), a_alto = Suma4(centro, Menos(alto));
			_mm_store_ps(dist, a_bajo);
			_mm_storeu_ps(dist + 3, a_alto);
			const int pasadas = ((_mm_movemask_ps(_mm_cmplt_ps(a_bajo, Menos(r4))) & 7) | (_mm_movemask_ps(_mm_cmplt_ps(a_alto, Menos(r4))) & 7) << 3) & caras;
			ciclos += static_cast<uint32_t>(__builtin_popcount(pasadas)) * d.coste[C_PASADA];
			int quedan = caras & ~pasadas;
			if (quedan)
				b.Reparte();
			for (; quedan; quedan &= quedan - 1)
			{
				const int k = __builtin_ctz(static_cast<unsigned>(quedan));
				const auto pon = [&](int eje, __m128 abajo, __m128 arriba) { return _mm_blendv_ps(abajo, arriba, _mm_load_ps(reinterpret_cast<const float*>(DONDE[k][eje]))); };
				Forma f{pon(0, En<0>(bajo), En<0>(alto)), pon(1, En<1>(bajo), En<1>(alto)), pon(2, En<2>(bajo), En<2>(alto))};
				if (!f.Mide(b))
					return 0;
				const __m128 n = _mm_load_ps(reinterpret_cast<const float*>(EJES[k]));
				Toque q;
				q.cual = NADA;
				q.ciclos = d.coste[C_NADA];
				int puntas, fuera, detras;
				Lejos(b, f, puntas, fuera, detras);
				q.ciclos += static_cast<uint32_t>(__builtin_popcount(detras)) * d.coste[C_DETRAS];
				puntas = ~puntas & 15;
				const int lados = ~(fuera | detras) & 15;
				bool frente = !(dist[k] <= b.radio);
				if (frente)
				{
					alignas(16) float v[4];
					_mm_store_ps(v, via);
					if (const uint32_t cuesta = Aparte(b, f, true, n, dist[k], 0.0f, k < 3 ? -v[k] : v[k - 3], d.coste))
						q.ciclos += cuesta, frente = false;
				}
				if (frente || (puntas | lados))
					Fino(b, f, true, n, Uno(dist[k]), frente, puntas, lados, d.coste, q);
				ciclos += q.ciclos;
				if (q.cual == NADA)
					continue;
				cara = q.cual == CARA; // also when it isn't the nearest
				if (!_mm_ucomilt_ss(q.t, _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(mejor)))))
				{
					ciclos += d.coste[C_CAJA_NO];
					continue;
				}
				ciclos += d.coste[C_CAJA_SI];
				mejor = Bits(q.t);
				normal = q.normal;
				punto = q.punto;
				veces++;
			}
		}
		if (ciclos > LARGO) // events would wait too long: the game's own code stops for them
			return 0;
		Deja<uint32_t>(m.ram + o_t, mejor);
		if (cara >= 0)
			m.ram[o_c] = static_cast<uint8_t>(cara);
		if (veces)
		{
			Deja3(m.ram + o_n, normal);
			Deja3(m.ram + o_p, punto);
			Deja<uint32_t>(m.ram + cuenta, Lee<uint32_t>(m.ram + cuenta) + veces);
		}
		Pon(m, v0, veces != 0);
		m.ciclos = ciclos;
		return 1;
	}
} // namespace ForjaMano
