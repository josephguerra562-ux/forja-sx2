// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: the walk down a tree of collision boxes (RenderWare's: each node of 12 bytes has its two boxes as six
// steps of 1/255 of its parent's). The game asks for the next leaf that a sphere, a line or an upright cylinder touches; what is left to look
// at is a stack of boxes in its memory. Bully's heavy places open some 70,000 boxes a second, 4 % of the EE.
// The arithmetic is the VU0's and COP1's as the recompiler makes it: the same SSE operations (chopped, denormals as zero: the EE thread's
// MXCSR), so the same bits; what the game computes and then doesn't look at is not computed.
#pragma once

#include "ForjaMano.h"
#include "x86/ForjaSumas.h"

#include <smmintrin.h>

namespace ForjaMano
{
	// COP1's addition: of the operand with the smaller exponent, the bits past the guard one don't count (ForjaSumas.h).
	static inline __m128 SumaFpu(__m128 d, __m128 t, bool resta = false)
	{
		const uint32_t e = ((static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(d))) >> 23) & 0xff) - ((static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(t))) >> 23) & 0xff);
		d = _mm_and_ps(d, _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(s_forja_add_masks.d[e & 511]))));
		t = _mm_and_ps(t, _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(s_forja_add_masks.t[e & 511]))));
		return resta ? _mm_sub_ss(d, t) : _mm_add_ss(d, t);
	}

	namespace choque
	{
		// Datos::dir. From gp, but for the first one and the three last.
		enum Direccion { PILA, ARBOL, CUANTOS, HOJA, CAJAS, HAY, MODO, RADIO, CENTRO, LINEA };
		enum Coste { C_ENTRA, C_PRUEBA, C_NODO, C_HOJA, C_SALE, C_LLAMA, C_ABRE, C_ESFERA, C_LINEA_1, C_LINEA_2, C_LINEA_3, C_CIL_1, C_CIL_2, C_CIL_3, C_METE };

		static inline __m128 Carga(const uint8_t* p) { return _mm_loadu_ps(reinterpret_cast<const float*>(p)); }
		static inline __m128i Mas(__m128 v) { return _mm_cmpgt_epi32(_mm_castps_si128(v), _mm_setzero_si128()); } // over zero, as VCLIP sees it
		static inline __m128i Menos(__m128 v) { return _mm_cmpgt_epi32(_mm_castps_si128(_mm_xor_ps(v, _mm_castsi128_ps(_mm_set1_epi32(INT32_MIN)))), _mm_setzero_si128()); }
		static inline int Bits(__m128i v) { return _mm_movemask_ps(_mm_castsi128_ps(v)); }
		// One of its first three is no number (all ones in its exponent): each one's rules differ there, so the game's own code does it.
		static inline bool Raro(__m128 v)
		{
			const __m128i e = _mm_set1_epi32(0x7f800000);
			return (Bits(_mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(v), e), e)) & 7) != 0;
		}

		// The sphere's own box against this one.
		static inline bool Esfera(__m128 centro, __m128 radio, __m128 min, __m128 max)
		{
			const __m128 a = _mm_sub_ps(_mm_add_ps(centro, radio), min), b = _mm_sub_ps(max, _mm_sub_ps(centro, radio));
			return (_mm_movemask_ps(_mm_or_ps(a, b)) & 7) == 0; // neither has a sign
		}

		// The line p-q against the box: an end inside, or a side's plane between the ends with the point there inside the side.
		static inline bool Linea(__m128 p, __m128 q, __m128 min, __m128 max, const uint32_t* coste, uint32_t& ciclos)
		{
			const __m128 p0 = _mm_sub_ps(min, p), p1 = _mm_sub_ps(max, p);
			ciclos += coste[C_LINEA_1];
			if ((Bits(_mm_and_si128(Menos(p0), Mas(p1))) & 7) == 7)
				return true;
			const __m128 q0 = _mm_sub_ps(min, q), q1 = _mm_sub_ps(max, q);
			ciclos += coste[C_LINEA_2];
			if ((Bits(_mm_and_si128(Menos(q0), Mas(q1))) & 7) == 7)
				return true;
			ciclos += coste[C_LINEA_3];
			const int de_min = Bits(Menos(_mm_mul_ps(p0, q0))) & 7, de_max = Bits(Menos(_mm_mul_ps(p1, q1))) & 7;
			if (!(de_min | de_max))
				return false;
			const __m128 pw = _mm_add_ps(p, _mm_setzero_ps());
			const auto cruza = [&](int cuales, __m128 dir, __m128 num) {
				const __m128 t = _mm_div_ps(num, _mm_blend_ps(dir, _mm_set1_ps(1.0f), 8)); // the fourth one isn't looked at
				for (int k = 0; k < 3; k++)
				{
					if (!(cuales & (1 << k)))
						continue;
					const __m128 a = k == 0 ? _mm_shuffle_ps(t, t, 0) : k == 1 ? _mm_shuffle_ps(t, t, 0x55) : _mm_shuffle_ps(t, t, 0xaa);
					const __m128 punto = _mm_add_ps(_mm_mul_ps(dir, a), pw);
					if (((Bits(_mm_and_si128(Mas(_mm_sub_ps(punto, min)), Menos(_mm_sub_ps(punto, max)))) | (1 << k)) & 7) == 7)
						return true;
				}
				return false;
			};
			return (de_min && cruza(de_min, _mm_sub_ps(q, p), p0)) || (de_max && cruza(de_max, _mm_sub_ps(p, q), p1));
		}

		// The upright cylinder against the box from above: its square, then its circle.
		static inline bool Cilindro(__m128 x, __m128 y, __m128 r, __m128 min, __m128 max, const uint32_t* coste, uint32_t& ciclos)
		{
			const __m128 min_y = _mm_shuffle_ps(min, min, 0x55), max_y = _mm_shuffle_ps(max, max, 0x55);
			ciclos += coste[C_CIL_1];
			if (_mm_ucomile_ss(SumaFpu(x, r), min) || !_mm_ucomilt_ss(SumaFpu(x, r, true), max))
				return false;
			ciclos += coste[C_CIL_2];
			if (_mm_ucomile_ss(SumaFpu(y, r), min_y) || !_mm_ucomilt_ss(SumaFpu(y, r, true), max_y))
				return false;
			ciclos += coste[C_CIL_3];
			const bool fuera_x = _mm_ucomilt_ss(x, min) || !_mm_ucomile_ss(x, max), fuera_y = _mm_ucomilt_ss(y, min_y) || !_mm_ucomile_ss(y, max_y);
			__m128 d = _mm_setzero_ps();
			if (fuera_x)
			{
				d = SumaFpu(x, _mm_ucomilt_ss(x, min) ? min : max, true);
				d = _mm_mul_ss(d, d);
			}
			if (fuera_y)
			{
				__m128 e = SumaFpu(y, _mm_ucomilt_ss(y, min_y) ? min_y : max_y, true);
				e = _mm_mul_ss(e, e);
				d = fuera_x ? SumaFpu(e, d) : e;
			}
			return _mm_ucomilt_ss(d, _mm_mul_ss(r, r));
		}

		// One more box on the stack: the game copies three words of each corner and leaves the third one's sign after them.
		static inline void Mete(uint8_t* caja, uint32_t cual, __m128 min, __m128 max)
		{
			const auto con_signo = [](__m128 v) {
				const __m128i a = _mm_shuffle_epi32(_mm_castps_si128(v), 0xa4);
				return _mm_blend_epi16(a, _mm_srai_epi32(a, 31), 0xc0);
			};
			Deja<uint16_t>(caja, static_cast<uint16_t>(cual));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(caja + 16), con_signo(min));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(caja + 32), con_signo(max));
			Deja<uint16_t>(caja + 48, 0);
		}

		alignas(16) inline constexpr int32_t CUAL[8][4] = {{0, 0, 0, 0}, {-1, 0, 0, 0}, {0, -1, 0, 0}, {-1, -1, 0, 0}, {0, 0, -1, 0}, {-1, 0, -1, 0}, {0, -1, -1, 0}, {-1, -1, -1, 0}};
	} // namespace choque

	inline constexpr uint32_t CHOQUE_1 = 0x27bdfff0u, CHOQUE_2 = 0x10000033u;

	inline bool EsChoque(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace choque;
		Firma s, b, x;
		if (!c.es(pc, 62, 0x4668d55d2dc83b5dull, s) || s.n != 10)
			return false;
		const uint32_t abre = s.dir[7];
		if (!c.es(abre, 313, 0x897d3e5c260121baull, b) || b.n != 47)
			return false;
		const auto iguales = [](const Firma& f, uint32_t v, std::initializer_list<int> cuales) {
			for (int i : cuales)
				if (f.dir[i] != v)
					return false;
			return true;
		};
		if (!iguales(s, s.dir[2], {3, 8}) || !iguales(b, s.dir[2], {2, 5, 9, 10, 18, 19, 23, 24, 25, 31, 32, 40, 41, 45, 46}) || !iguales(b, s.dir[1], {0}) || !iguales(b, s.dir[0], {1, 27}) ||
			!iguales(b, s.dir[9], {3, 26}) || !iguales(b, b.dir[4], {11, 33}) || !iguales(b, b.dir[6], {12, 14, 28, 34, 36}) || !iguales(b, b.dir[6] + 4, {13, 15, 35, 37}) ||
			!iguales(b, b.dir[7], {29}) || !iguales(b, b.dir[8], {17, 22, 30, 39, 44}) || !iguales(b, b.dir[16], {38}) || !iguales(b, b.dir[20], {42}) || !iguales(b, b.dir[21], {43}))
			return false;
		if (!c.es(b.dir[7], 38, 0x8d830fe8064e4618ull, x) || !c.es(b.dir[8], 21, 0xadb31748c72f53ceull, x) || !c.es(b.dir[16], 81, 0x4eb4d43406ddb318ull, x) || !c.es(b.dir[21], 142, 0xeaeb44dda8d0b190ull, x))
			return false;
		d.dir[PILA] = s.dir[0];
		d.dir[ARBOL] = s.dir[1];
		d.dir[CUANTOS] = s.dir[2];
		d.dir[HOJA] = s.dir[4];
		d.dir[CAJAS] = s.dir[5];
		d.dir[HAY] = s.dir[6];
		d.dir[MODO] = s.dir[9];
		d.dir[RADIO] = b.dir[4];
		d.dir[CENTRO] = b.dir[6];
		d.dir[LINEA] = b.dir[20];
		d.coste[C_ENTRA] = c.coste(pc, 0, 2);
		d.coste[C_PRUEBA] = c.coste(pc, 53, 55);
		d.coste[C_NODO] = c.coste(pc, 3, 20) + c.coste(pc, 21, 24) + c.coste(pc, 28, 32) + c.coste(pc, 33, 34) + c.coste(pc, 36, 37);
		d.coste[C_HOJA] = c.coste(pc, 38, 43) + c.coste(pc, 46, 49);
		d.coste[C_SALE] = c.coste(pc, 58, 60);
		d.coste[C_LLAMA] = c.coste(pc, 50, 52);
		d.coste[C_ABRE] = c.coste(abre, 0, 44) + 6 * c.coste(abre, 45, 50) + c.coste(abre, 82, 90) + c.coste(abre, 91, 100) + c.coste(abre, 201, 210) + c.coste(abre, 307, 312);
		d.coste[C_ESFERA] = c.coste(abre, 105, 111) + c.coste(b.dir[7], 0, 32) + c.coste(b.dir[7], 34, 37);
		d.coste[C_LINEA_1] = c.coste(abre, 182, 188) + c.coste(b.dir[21], 0, 24);
		d.coste[C_LINEA_2] = c.coste(b.dir[21], 26, 28) + c.coste(b.dir[21], 139, 141);
		d.coste[C_LINEA_3] = c.coste(b.dir[21], 29, 93) + 6 * c.coste(b.dir[21], 107, 109);
		d.coste[C_CIL_1] = c.coste(abre, 125, 142);
		d.coste[C_CIL_2] = c.coste(abre, 143, 157);
		d.coste[C_CIL_3] = c.coste(abre, 158, 168) + c.coste(b.dir[16], 0, 6) + c.coste(b.dir[16], 32, 36) + c.coste(b.dir[16], 61, 66) + c.coste(b.dir[16], 70, 74) + c.coste(b.dir[16], 79, 80);
		d.coste[C_METE] = c.coste(abre, 112, 124) + c.coste(b.dir[8], 0, 20);
		return true;
	}

	inline uint32_t HazChoque(Maquina& m, const Datos& d)
	{
		using namespace choque;
		constexpr uint32_t RAM = 0x2000000, TODOS = 65536 * 64;
		const uint32_t g = U(m, gp), pila = d.dir[PILA];
		if (g < 0x10000 || g >= RAM - 0x10000 || pila >= RAM - TODOS)
			return 0;
		const auto global = [&](int cual) { return m.ram + (g + d.dir[cual]); };
		const uint8_t* const arbol = Dir(m, Lee<uint32_t>(global(ARBOL)) + 36, 4);
		uint8_t* const marco = Dir(m, U(m, sp) - 16, 16);
		const uint8_t* const centro = Dir(m, d.dir[CENTRO], 16);
		const uint8_t* const radio = Dir(m, d.dir[RADIO], 4);
		const uint8_t* const linea = Dir(m, d.dir[LINEA], 32);
		if (!arbol || !marco || !centro || !radio || !linea)
			return 0;
		const uint8_t* const nodos = Dir(m, Lee<uint32_t>(arbol), 65536 * 12);
		if (!nodos)
			return 0;
		const uint32_t modo = Lee<uint32_t>(global(MODO));
		uint32_t n = Lee<uint16_t>(global(CUANTOS)), ciclos = d.coste[C_ENTRA];
		const __m128 c_o_p = Carga(modo == 2 ? linea : centro), q = Carga(linea + 16);
		const __m128 r = _mm_load_ss(reinterpret_cast<const float*>(modo == 1 ? centro + 12 : radio)), r3 = _mm_shuffle_ps(r, r, 0), y = _mm_shuffle_ps(c_o_p, c_o_p, 0x55);
		if (Raro(c_o_p) || Raro(q) || Raro(r3))
			return 0;
		const auto toca = [&](__m128 min, __m128 max) {
			switch (modo)
			{
				case 1: ciclos += d.coste[C_ESFERA]; return Esfera(c_o_p, r3, min, max);
				case 2: return Linea(c_o_p, q, min, max, d.coste, ciclos);
				case 3: return Cilindro(c_o_p, y, r, min, max, d.coste, ciclos);
				default: return false;
			}
		};
		for (bool uno = false;; uno = true)
		{
			ciclos += d.coste[C_PRUEBA];
			if (n == 0)
			{
				Deja<uint32_t>(global(MODO), 0);
				Pon(m, v0, 0xffff);
				m.ciclos = ciclos + d.coste[C_SALE];
				return 1;
			}
			uint8_t* caja = m.ram + pila + (n - 1) * 64;
			const __m128 min = Carga(caja + 16), max = Carga(caja + 32);
			const bool raro = Raro(min) || Raro(max);
			if (raro && !uno)
				return 0;
			if (raro || (uno && static_cast<int64_t>(ciclos) >= m.libres)) // or an event is due: the game's own code goes on from the loop's test
			{
				Deja<uint64_t>(marco, m.r[ra][0]);
				Pon(m, sp, U(m, sp) - 16);
				m.ciclos = ciclos;
				return d.pc + 53 * 4;
			}
			const uint32_t este = Lee<uint16_t>(caja);
			const bool segundo = (este & 0x8000) != 0;
			const uint8_t* const nodo = nodos + (este & 0x7fff) * 12;
			const uint32_t hijo = Lee<uint16_t>(nodo + (segundo ? 10 : 8));
			Deja<uint16_t>(global(CUANTOS), static_cast<uint16_t>(--n));
			ciclos += d.coste[C_NODO];
			if (nodo[3] & (segundo ? 0x80 : 0x40))
			{
				Deja<uint16_t>(global(HOJA), static_cast<uint16_t>(hijo));
				Deja<uint16_t>(global(CAJAS), segundo ? nodo[7] >> 4 : nodo[7] & 15);
				Deja<uint16_t>(global(HAY), 1);
				Pon(m, v0, hijo);
				m.ciclos = ciclos + d.coste[C_HOJA] + d.coste[C_SALE];
				return 1;
			}
			ciclos += d.coste[C_LLAMA] + d.coste[C_ABRE];
			const uint8_t* const abierto = nodos + hijo * 12;
			const __m128 paso = _mm_mul_ps(_mm_sub_ps(max, min), _mm_castsi128_ps(_mm_set1_epi32(0x3b80807f))), base = _mm_add_ps(min, _mm_setzero_ps());
			const auto pasos = [&](int de) { return _mm_add_ps(_mm_mul_ps(paso, _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(Lee<int32_t>(abierto + de))))), base); };
			const __m128 corte_min = pasos(0), corte_max = pasos(4);
			const __m128 de_min = _mm_load_ps(reinterpret_cast<const float*>(CUAL[abierto[3] & 7])), de_max = _mm_load_ps(reinterpret_cast<const float*>(CUAL[(abierto[3] >> 3) & 7]));
			const __m128 b_min = _mm_blendv_ps(corte_min, min, de_min), b_max = _mm_blendv_ps(corte_max, max, de_max);
			if (toca(b_min, b_max))
			{
				Mete(caja, hijo | 0x8000, b_min, b_max);
				caja += 64;
				n++;
				ciclos += d.coste[C_METE];
			}
			const __m128 a_min = _mm_blendv_ps(min, corte_min, de_min), a_max = _mm_blendv_ps(max, corte_max, de_max);
			if (toca(a_min, a_max))
			{
				Mete(caja, hijo, a_min, a_max);
				n++;
				ciclos += d.coste[C_METE];
			}
			Deja<uint16_t>(global(CUANTOS), static_cast<uint16_t>(n));
		}
	}
} // namespace ForjaMano
