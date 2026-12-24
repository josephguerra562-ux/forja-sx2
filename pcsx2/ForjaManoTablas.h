// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: searches in tables. Three of them: the two keys around a time in an animation, whether something is in an
// object's short lists, and the spheres of a moving object against another one's tree of boxes (up to the first triangle that it finds).
// The first one is RenderWare's, for its compressed animations: an animation is a list of keys of 8 bytes, each with its time (9 bits) and, in the
// 11 bits below it, which key of the same bone comes before (the bone itself, for its first one). For each bone it leaves the two keys around the
// time, looking at the whole list from the start. Bully does it some hundreds of times a second (each change of animation), 16,000 of the PS2's
// cycles each.
#pragma once

#include "ForjaManoChoque.h"

#include <algorithm>
#include <initializer_list>
#include <smmintrin.h>
#include <utility>

namespace ForjaMano
{
	namespace claves
	{
		enum Coste { C_ENTRA, C_HUESO, C_GUARDA, C_PRIMERO, C_ESPERA, C_ANTES, C_LEJOS, C_HALLA, C_SALE };
		constexpr uint32_t LAZO = 84, TIEMPO = 0xff800, CUAL = 0x7ff, CLAVES = 2048, TAM = 8, TODAS = (CLAVES + 16) * TAM;

		static inline uint32_t Clave(const uint8_t* claves, uint32_t k) { return Lee<uint32_t>(claves + k * TAM); }
		// The first words of the four keys from this one.
		static inline __m128i Cuatro(const uint8_t* p)
		{
			return _mm_castps_si128(_mm_shuffle_ps(_mm_loadu_ps(reinterpret_cast<const float*>(p)), _mm_loadu_ps(reinterpret_cast<const float*>(p + 16)), 0x88));
		}
		static inline uint32_t Antes(__m128i cuatro, __m128i tiempo) // which are before the time
		{
			return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(tiempo, _mm_and_si128(cuatro, _mm_set1_epi32(TIEMPO))))));
		}
		static inline __m128i Previas(const uint8_t* claves, const uint8_t* p) // of the four keys from this one, the first words of the keys before them
		{
			const auto una = [&](uint32_t i) { return static_cast<int>(Clave(claves, Lee<uint16_t>(p + i * TAM) & CUAL)); };
			return _mm_insert_epi32(_mm_insert_epi32(_mm_insert_epi32(_mm_cvtsi32_si128(una(0)), una(1), 1), una(2), 2), una(3), 3);
		}

		struct Vista
		{
			const uint8_t* claves; // the list
			uint8_t* huesos; // what it leaves: two addresses for each bone
			uint32_t dir, paso, n, tiempo;
		};

		// All that is looked at or written, with nothing written on what is looked at.
		inline bool Mira(const Maquina& m, uint32_t anim, uint64_t n, Vista& v)
		{
			const uint32_t este = U(m, a0);
			const uint8_t* const de = Dir(m, este, 76);
			const uint8_t* const a = Dir(m, anim, 20);
			if (!de || !a || ((este | anim) & 3) || n - 1 >= 64 || m.r[a2][0] != TAM || m.r[a3][0] > (TIEMPO >> 4))
				return false;
			const uint8_t* const tipo = Dir(m, Lee<uint32_t>(a), 8);
			v.n = static_cast<uint32_t>(n);
			v.paso = Lee<uint32_t>(de + 36);
			v.dir = Lee<uint32_t>(a + 16);
			v.tiempo = static_cast<uint32_t>(m.r[a3][0]) << 4;
			v.claves = Dir(m, v.dir, TODAS);
			if (!tipo || !v.claves || (v.dir & 3) || v.paso - 8 > 248 || (v.paso & 3) || Lee<uint32_t>(tipo + 4) != v.paso)
				return false;
			v.huesos = Dir(m, este + 76, v.n * v.paso);
			if (!v.huesos)
				return false;
			const auto aparte = [&](const uint8_t* p, uint32_t cuanto) { return p + cuanto <= v.huesos || p >= v.huesos + v.n * v.paso; };
			return aparte(v.claves, TODAS) && aparte(a, 20) && aparte(tipo, 8);
		}

		// Each key's bone, up to this one: the one of the key before it. False: they aren't in order.
		inline bool Huesos(const uint8_t* claves, uint32_t n, uint32_t hasta, uint8_t* hueso)
		{
			__m128i mal = _mm_setzero_si128(), menos = _mm_add_epi32(_mm_set1_epi32(static_cast<int>(n)), _mm_setr_epi32(-1, 0, 1, 2));
			for (uint32_t k = n; k < hasta; k += 4)
			{
				const uint8_t* const p = claves + k * TAM;
				mal = _mm_or_si128(mal, _mm_cmpgt_epi32(_mm_and_si128(Cuatro(p), _mm_set1_epi32(CUAL)), menos));
				menos = _mm_add_epi32(menos, _mm_set1_epi32(4));
				for (uint32_t i = 0; i < 4; i++)
					hueso[k + i] = hueso[Lee<uint16_t>(p + i * TAM) & CUAL];
			}
			return _mm_testz_si128(mal, mal);
		}

		// The list from the key k, with the bones of "hay" done and up to "todos". 1, or the loop's PC with the registers it needs there.
		// The PS2 goes back from a key to its bone one by one: in all, once through each key before the time. Those cycles are counted there.
		inline uint32_t Sigue(Maquina& m, const Datos& d, const Vista& v, uint32_t anim, uint32_t lazo, uint32_t k, uint64_t hay, uint64_t todos, uint32_t ciclos)
		{
			const uint8_t* const claves = v.claves;
			const uint32_t por_clave = d.coste[C_LEJOS], empieza = k;
			const bool primera = ciclos == 0;
			const __m128i tiempo = _mm_set1_epi32(static_cast<int>(v.tiempo));
			// the keys before the time, of which there's a long run at the start, say nothing yet
			if (hay != todos)
			{
				uint32_t despues = 0;
				const uint32_t cuatro = 4 * d.coste[C_ESPERA];
				for (; k < CLAVES && ciclos < m.libres; k += 4, ciclos += cuatro)
					if ((despues = Antes(Cuatro(claves + k * TAM), tiempo) ^ 15) != 0)
						break;
				if (despues)
				{
					const uint32_t van = static_cast<uint32_t>(__builtin_ctz(despues));
					k += van;
					ciclos += van * d.coste[C_ESPERA];
				}
			}
			alignas(16) uint8_t hueso[CLAVES + 8];
			for (int i = 0; i < 64; i += 16)
				_mm_store_si128(reinterpret_cast<__m128i*>(hueso + i), _mm_add_epi8(_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15), _mm_set1_epi8(static_cast<char>(i))));
			const uint32_t de = k, sabidos = !primera && Huesos(claves, v.n, std::min(k, CLAVES), hueso) ? std::min(k, CLAVES) : v.n;
			const int64_t quedan = m.libres > ciclos ? (m.libres - ciclos) / por_clave : 0; // keys until the next event
			int64_t fin = quedan < CLAVES ? k + quedan : CLAVES;
			uint32_t otras = 0; // cycles past the ones of a key that is only looked at
			while (hay != todos)
			{
				if (k >= CLAVES || (static_cast<int64_t>(k) >= fin && k != empieza))
					goto para;
				// of the next 16, the ones with their previous key before the time
				uint32_t cuales = 0;
				for (uint32_t i = 0; i < 16; i += 4)
					cuales |= Antes(Previas(claves, claves + (k + i) * TAM), tiempo) << i;
				const uint32_t base = k;
				for (k += 16; cuales; cuales &= cuales - 1)
				{
					const uint32_t esta = base + static_cast<uint32_t>(__builtin_ctz(cuales)), w = Clave(claves, esta);
					if ((w & TIEMPO) < v.tiempo)
					{
						otras -= por_clave - d.coste[C_ANTES];
						continue;
					}
					uint32_t cual = Clave(claves, w & CUAL) & CUAL;
					for (uint32_t pasos = 0; cual >= sabidos && pasos < CLAVES; pasos++)
						cual = Clave(claves, cual) & CUAL;
					if (cual >= sabidos)
					{
						k = esta;
						goto para;
					}
					cual = hueso[cual];
					uint8_t* const par = v.huesos + cual * v.paso;
					Deja<uint32_t>(par, v.dir + (w & CUAL) * TAM);
					Deja<uint32_t>(par + 4, v.dir + esta * TAM);
					hay |= 1ull << cual;
					otras += d.coste[C_HALLA];
					fin--;
					if (hay == todos)
					{
						k = esta + 1;
						break;
					}
				}
			}
			m.ciclos = ciclos + (k - de) * por_clave + otras + d.coste[C_SALE];
			return 1;
		para:
			if (k == empieza && primera) // not even one
				return 0;
			m.r[t0][0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(anim)));
			Pon(m, a1, v.n);
			Pon(m, t1, v.dir + k * TAM);
			m.r[t2][0] = hay;
			m.r[t3][0] = todos;
			m.ciclos = ciclos + (k - de) * por_clave + otras;
			return lazo;
		}

		inline bool Costes(const Codigo& c, uint32_t pc, Datos& d)
		{
			Firma s;
			if (!c.es(pc, 88, 0xdf9af35e79e54f42ull, s) || s.n != 0)
				return false;
			d.coste[C_ENTRA] = c.coste(pc, 0, 12) + c.coste(pc, 29, 31) + c.coste(pc, 32, 33);
			d.coste[C_HUESO] = c.coste(pc, 13, 18) + c.coste(pc, 24, 31);
			d.coste[C_GUARDA] = c.coste(pc, 13, 17) + c.coste(pc, 19, 28) - c.coste(pc, 13, 18) - c.coste(pc, 24, 28);
			d.coste[C_PRIMERO] = c.coste(pc, 34, 44) + c.coste(pc, 84, 85);
			const uint32_t cadena = c.coste(pc, 66, 72);
			d.coste[C_ESPERA] = c.coste(pc, 38, 44) + c.coste(pc, 45, 46) + cadena;
			d.coste[C_ANTES] = c.coste(pc, 47, 56) + c.coste(pc, 83, 85) + cadena;
			d.coste[C_LEJOS] = c.coste(pc, 47, 56) + c.coste(pc, 57, 63) + c.coste(pc, 84, 85);
			d.coste[C_HALLA] = c.coste(pc, 64, 65) + c.coste(pc, 68, 72) + c.coste(pc, 73, 85) - c.coste(pc, 84, 85) - (c.coste(pc, 57, 63) - c.coste(pc, 57, 62));
			d.coste[C_SALE] = c.coste(pc, 86, 87);
			return true;
		}
	} // namespace claves

	inline constexpr uint32_t CLAVES_1 = 0x8c880000u, CLAVES_2 = 0x0000582du, CLAVES_LAZO_1 = 0x554bffdau, CLAVES_LAZO_2 = 0x952d0000u;

	inline bool EsClaves(const Codigo& c, uint32_t pc, Datos& d) { return claves::Costes(c, pc, d); }
	inline bool EsClavesLazo(const Codigo& c, uint32_t pc, Datos& d) { return pc >= claves::LAZO * 4 && claves::Costes(c, pc - claves::LAZO * 4, d); }

	inline uint32_t HazClaves(Maquina& m, const Datos& d)
	{
		using namespace claves;
		const uint8_t* const este = Dir(m, U(m, a0), 76);
		Vista v;
		if (!este)
			return 0;
		const uint32_t anim = Lee<uint32_t>(este);
		if (!Mira(m, anim, static_cast<uint64_t>(static_cast<int64_t>(Lee<int32_t>(este + 44))), v))
			return 0;
		// the first two keys of each bone, in the order of the bones
		const __m128i tiempo = _mm_set1_epi32(static_cast<int>(v.tiempo));
		const uint64_t todos = ~0ull >> (64 - v.n);
		uint64_t hay = 0;
		for (uint32_t i = 0; i < v.n; i += 4)
			hay |= static_cast<uint64_t>(Antes(Cuatro(v.claves + (v.n + i) * TAM), tiempo) ^ 15) << i;
		hay &= todos;
		uint32_t ciclos = d.coste[C_ENTRA] + v.n * d.coste[C_HUESO];
		for (uint64_t q = hay; q; q &= q - 1)
		{
			const uint32_t i = static_cast<uint32_t>(__builtin_ctzll(q));
			Deja<uint32_t>(v.huesos + i * v.paso, v.dir + i * TAM);
			Deja<uint32_t>(v.huesos + i * v.paso + 4, v.dir + (v.n + i) * TAM);
			ciclos += d.coste[C_GUARDA];
		}
		if (hay == todos)
		{
			m.ciclos = ciclos + d.coste[C_SALE];
			return 1;
		}
		return Sigue(m, d, v, anim, d.pc + LAZO * 4, 2 * v.n, hay, todos, ciclos + d.coste[C_PRIMERO]);
	}

	inline uint32_t HazClavesLazo(Maquina& m, const Datos& d)
	{
		using namespace claves;
		const uint32_t anim = U(m, t0);
		Vista v;
		if (!Mira(m, anim, m.r[a1][0], v))
			return 0;
		const uint32_t desde = U(m, t1) - v.dir;
		if ((desde & (TAM - 1)) || desde >= CLAVES * TAM)
			return 0;
		return Sigue(m, d, v, anim, d.pc, desde / TAM, m.r[t2][0], m.r[t3][0], 0);
	}

	// Is this one in any of the four short lists of another, or the last one it looks at?
	inline constexpr uint32_t ESTA_1 = 0x27bdffa0u, ESTA_2 = 0xffbf0050u;

	inline bool EsEsta(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma s, a, b;
		if (!c.es(pc, 47, 0x69e5718166e29cbaull, s) || s.n != 1 || !c.es(s.dir[0], 2, 0x08329f20fceb6fedull, a) || a.n != 1 || !c.es(a.dir[0], 4, 0x4b814515120f6656ull, b))
			return false;
		const uint32_t cuantos = c.coste(pc, 26, 28) + c.coste(s.dir[0], 0, 1) + c.coste(a.dir[0], 0, 3);
		d.coste[0] = c.coste(pc, 0, 10) + 4 * (c.coste(pc, 33, 35) + c.coste(pc, 11, 17) + cuantos + c.coste(pc, 29, 30) + c.coste(pc, 32, 32)) + c.coste(pc, 33, 34) + c.coste(pc, 36, 46);
		d.coste[1] = c.coste(pc, 18, 23) + cuantos + c.coste(pc, 29, 31);
		d.coste[2] = c.coste(pc, 0, 10);
		d.coste[3] = c.coste(pc, 33, 35) + c.coste(pc, 11, 17) + cuantos + c.coste(pc, 29, 30) + c.coste(pc, 32, 32);
		d.coste[4] = c.coste(pc, 33, 35) + c.coste(pc, 11, 17) + cuantos + c.coste(pc, 29, 31) + c.coste(pc, 18, 22) + c.coste(pc, 24, 25) + c.coste(pc, 39, 46);
		return true;
	}

	inline uint32_t HazEsta(Maquina& m, const Datos& d)
	{
		const uint32_t dir = U(m, a0), cual = U(m, a1);
		const uint8_t* const este = Dir(m, dir, 808);
		if (!este || (dir & 3) || m.r[a1][0] != static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(cual))))
			return 0;
		const __m128i cuantos = _mm_loadu_si128(reinterpret_cast<const __m128i*>(este + 196));
		if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(cuantos, _mm_set1_epi32(6)))))
			return 0;
		uint32_t van = 0;
		for (uint32_t g = 0; g < 4; g++)
		{
			const int32_t n = Lee<int32_t>(este + 196 + g * 4);
			const uint8_t* p = este + 212 + g * 148;
			for (int32_t i = 0; i < n; i++, p += 24, van++)
				if (Lee<uint32_t>(p) == cual)
				{
					m.r[v0][0] = 1;
					m.ciclos = d.coste[2] + g * d.coste[3] + van * d.coste[1] + d.coste[4];
					return 1;
				}
		}
		m.r[v0][0] = Lee<uint32_t>(este + 804) == cual;
		m.ciclos = d.coste[0] + van * d.coste[1];
		return 1;
	}

	// The spheres of a moving object against another one made of triangles in a tree of boxes: the start of it, up to the first triangle that the tree
	// finds. Bully asks it thousands of times a second, of each pair of objects near each other, and most of the times there's none. With where the two
	// are now and where they go (four matrices), each sphere goes to the other one's space and how far one moves past the other is added to its radius:
	// that's the sphere that the tree is asked for (ForjaManoChoque.h). With a triangle, or an event due before the tree ends, the game's code goes on
	// from there, with what it would have on its stack. Only when the other one has no spheres or boxes of its own: the rest is left to the game's code.
	namespace barrido
	{
		using namespace choque;
		// Datos::dir and coste: first the ones of the tree, that HazChoque looks at
		enum Direccion { UNO = 16, K_ENTRA, K_UNA, K_TODAS, K_SALTA, K_CON_FILTRO, K_SIN_FILTRO, K_PREGUNTA, K_NADA, K_SALE, K_VUELVE, PREGUNTA, EL_ARBOL };
		constexpr uint32_t TRIANGULO = 692, MARCO = 1152, SIGUE_PREGUNTA = 25, LAZO_ARBOL = 53;
		constexpr int64_t AL_MENOS = 8000; // cycles: an event may wait that long, 27 us
		constexpr int CAJAS_TODAS = 256 * 64; // more than any tree's open boxes, with the sphere before them

		// x, y and z of a matrix times those of v
		static inline __m128 Por(const __m128* m, __m128 v)
		{
			return _mm_add_ps(_mm_add_ps(_mm_mul_ps(m[0], _mm_shuffle_ps(v, v, 0)), _mm_mul_ps(m[1], _mm_shuffle_ps(v, v, 0x55))), _mm_mul_ps(m[2], _mm_shuffle_ps(v, v, 0xaa)));
		}
		static inline __m128 Con(const __m128* m, __m128 v) // and its place
		{
			return _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(m[3], _mm_set1_ps(1.0f)), _mm_mul_ps(m[0], _mm_shuffle_ps(v, v, 0))), _mm_mul_ps(m[1], _mm_shuffle_ps(v, v, 0x55))), _mm_mul_ps(m[2], _mm_shuffle_ps(v, v, 0xaa)));
		}
		static inline void Mayor(__m128i& mayor, __m128 v) { mayor = _mm_max_epi32(mayor, _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(INT32_MAX))); }
		static inline bool Cabe(__m128i mayor, int cuales) { return !(Bits(_mm_cmpgt_epi32(mayor, _mm_set1_epi32(0x49800000))) & cuales); } // under 2^20: nothing overflows
		static inline __m128 Tres(const uint8_t* p) { return _mm_castsi128_ps(_mm_insert_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)), Lee<int32_t>(p + 8), 2)); }
		static inline void DejaTres(uint8_t* p, __m128 v)
		{
			_mm_storel_epi64(reinterpret_cast<__m128i*>(p), _mm_castps_si128(v));
			Deja<int32_t>(p + 8, _mm_extract_epi32(_mm_castps_si128(v), 2));
		}
	} // namespace barrido

	inline constexpr uint32_t BARRIDO_1 = 0x27bdfb80u, BARRIDO_2 = 0xffbf00b0u;

	inline bool EsBarrido(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace barrido;
		Firma s, t, q, x;
		if (!c.es(pc, 694, 0x177ae26b70496650ull, s) || s.n != 29 || !c.es(pc + 694 * 4, 439, 0x754b9486b1c105f7ull, t) || s.dir[0] != s.dir[3])
			return false;
		const uint32_t inversa = s.dir[1], producto = s.dir[2], pregunta = s.dir[28];
		if (!c.es(inversa, 30, 0x63532cf61b6f4318ull, x) || !c.es(producto, 36, 0x02f482cb99f57a86ull, x) || x.n != 1)
			return false;
		const uint32_t copia = x.dir[0];
		if (!c.es(copia, 11, 0xebf29c3bbfe592a6ull, x) || !c.es(pregunta, 29, 0x53a99f4043e0f375ull, q) || q.n != 10 || !c.es(q.dir[4], 10, 0xfa87fa94d921004eull, x) || !EsChoque(c, q.dir[9], d))
			return false;
		const uint32_t abre = q.dir[7];
		if (!c.es(q.dir[9], 62, 0x4668d55d2dc83b5dull, x) || x.dir[7] != abre || q.dir[0] != d.dir[MODO] || q.dir[1] != d.dir[MODO] || q.dir[2] != d.dir[CENTRO] || d.dir[RADIO] != d.dir[CENTRO] + 12 ||
			q.dir[3] != d.dir[ARBOL] || q.dir[5] != d.dir[CUANTOS] || q.dir[6] != d.dir[HAY] || q.dir[8] != d.dir[CAJAS])
			return false;
		const auto k = [&](int de, int a) { return c.coste(pc, de, a); };
		d.dir[UNO] = s.dir[0];
		d.dir[K_ENTRA] = k(0, 21) + k(22, 23) + k(26, 35) + k(37, 61) + c.coste(inversa, 0, 29) + k(62, 65) + c.coste(producto, 0, 31) + c.coste(copia, 0, 10) + c.coste(producto, 32, 35) + k(66, 84) + k(90, 98) + k(1099, 1102);
		d.dir[K_UNA] = k(85, 87);
		d.dir[K_TODAS] = k(88, 89);
		d.dir[K_SALTA] = k(99, 99) + k(101, 108) + k(1099, 1102);
		d.dir[K_CON_FILTRO] = k(99, 99) + k(101, 107) + k(109, 143);
		d.dir[K_SIN_FILTRO] = k(99, 100) + k(110, 143);
		d.dir[K_PREGUNTA] = k(163, 164) + k(166, 167) + k(295, 297) + k(299, 301) + k(323, 377) + k(378, 379) + k(634, 637) + k(639, 641) + k(664, 665) + k(666, 668) + k(669, 685) + k(687, 691) +
			c.coste(pregunta, 0, 4) + c.coste(pregunta, 8, 16) + c.coste(q.dir[4], 0, 9) + c.coste(pregunta, 17, 22) + d.coste[C_ABRE] + 2 * d.coste[C_ESFERA] + c.coste(pregunta, 23, 24) + c.coste(pregunta, 25, 28);
		d.dir[K_NADA] = k(692, 693) + k(891, 893) + k(895, 896) + k(1098, 1102);
		d.dir[K_SALE] = k(1103, 1105) + k(1120, 1132);
		d.dir[K_VUELVE] = c.coste(pregunta, 25, 28);
		d.dir[PREGUNTA] = pregunta;
		d.dir[EL_ARBOL] = q.dir[9];
		d.pc = pc;
		return true;
	}

	inline uint32_t HazBarrido(Maquina& m, const Datos& d)
	{
		using namespace barrido;
		constexpr uint32_t RAM = 0x2000000;
		const uint32_t g = U(m, gp), pila = U(m, sp), marco = pila - MARCO, golpe = U(m, t2);
		const uint8_t* const de_a = Dir(m, U(m, a0), 64);
		const uint8_t* const a_a = Dir(m, U(m, a1), 64);
		const uint8_t* const de_b = Dir(m, U(m, a3), 64);
		const uint8_t* const a_b = Dir(m, U(m, t0), 64);
		const uint8_t* const pa = Dir(m, U(m, a2), 60);
		const uint8_t* const pb = Dir(m, U(m, t1), 60);
		uint8_t* const f = Dir(m, marco - 512, MARCO + 512 + 64);
		if (!de_a || !a_a || !de_b || !a_b || !pa || !pb || !f || !golpe || g < 0x10000 || g >= RAM - 0x10000 || ((U(m, a0) | U(m, a1) | U(m, a3) | U(m, t0) | pila) & 15) || ((U(m, a2) | U(m, t1) | golpe) & 3))
			return 0;
		const uint32_t modelo_a = Lee<uint32_t>(pa + 56), modelo_b = Lee<uint32_t>(pb + 56);
		const uint8_t* const ma = Dir(m, modelo_a, 32);
		const uint8_t* const mb = Dir(m, modelo_b, 32);
		uint8_t* const g_hit = Dir(m, golpe, 40);
		const uint8_t* const args = f + 512 + MARCO;
		if (!modelo_a || !modelo_b || !ma || !mb || !g_hit || args[0] || args[8] || (Lee<uint32_t>(args + 32) & 11) != 11 || mb[30] || mb[31] || Lee<int16_t>(mb + 28) <= 0)
			return 0;
		const uint32_t arbol = Lee<uint32_t>(mb + 20), esferas = Lee<uint32_t>(ma);
		const bool una = m.r[t3][0] != 0, filtro = args[24] != 0;
		const int32_t cuantas = una ? 1 : static_cast<int8_t>(ma[30]);
		const uint8_t* const cabeza = Dir(m, arbol, 40);
		const uint8_t* const esfera = Dir(m, esferas, 20 * 128);
		if (!arbol || !cabeza || !esfera || cuantas <= 0 || (arbol & 15) || (esferas & 3))
			return 0;
		const uint8_t* const nodos = Dir(m, Lee<uint32_t>(cabeza + 36), 65536 * 12);
		uint8_t* const centro = m.ram + d.dir[CENTRO];
		uint8_t* const cajas = m.ram + d.dir[PILA];
		if (!nodos || d.dir[CENTRO] >= d.dir[PILA] || d.dir[PILA] >= RAM - 65536 * 64 || d.dir[LINEA] >= RAM - 32)
			return 0;
		// nothing of what is looked at is where it writes: the hit's part, the tree's boxes and its few words by gp
		const uint8_t* const uno = g_hit + 36;
		const uint8_t* const palabras = m.ram + (g + d.dir[MODO]) - 64;
		const auto pisa = [](const uint8_t* p, int n, const uint8_t* q, int cuanto) { return q + cuanto > p && q < p + n; };
		for (const auto& [p, n] : {std::pair<const uint8_t*, int>{de_a, 64}, {a_a, 64}, {de_b, 64}, {a_b, 64}, {pa, 60}, {pb, 60}, {ma, 32}, {mb, 32}, {cabeza, 40}, {esfera, 20 * 128}, {f, MARCO + 512 + 64}, {g_hit, 40}})
			if ((p != g_hit && pisa(p, n, uno, 4)) || pisa(p, n, centro, CAJAS_TODAS) || pisa(p, n, palabras, 128))
				return 0;

		const __m128 a[4] = {Carga(de_a), Carga(de_a + 16), Carga(de_a + 32), Carga(de_a + 48)}, b[4] = {Carga(de_b), Carga(de_b + 16), Carga(de_b + 32), Carga(de_b + 48)};
		const __m128 a_va = Carga(a_a + 48), b_va = Carga(a_b + 48), min = Carga(cabeza), max = Carga(cabeza + 16), cero = _mm_setzero_ps();
		__m128i mayor = _mm_setzero_si128();
		for (int i = 0; i < 4; i++)
			Mayor(mayor, a[i]), Mayor(mayor, b[i]);
		Mayor(mayor, a_va), Mayor(mayor, b_va), Mayor(mayor, min), Mayor(mayor, max);
		__m128i mayor_radio = _mm_setzero_si128();
		for (int32_t i = 0; i < cuantas; i++)
			Mayor(mayor, Tres(esfera + i * 20)), Mayor(mayor_radio, _mm_load_ss(reinterpret_cast<const float*>(esfera + i * 20 + 12)));
		if (!Cabe(mayor, 7) || !Cabe(mayor_radio, 1))
			return 0;
		const __m128 mueve_a = _mm_sub_ps(a_va, a[3]), mueve_b = _mm_sub_ps(b_va, b[3]);
		// to the other one's space: its turn's transpose and its place's opposite
		const __m128 bajo = _mm_unpacklo_ps(b[0], b[1]), alto = _mm_unpackhi_ps(b[0], b[1]), z_y_0 = _mm_and_ps(b[2], _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)));
		__m128 inv[4] = {_mm_shuffle_ps(bajo, z_y_0, _MM_SHUFFLE(3, 0, 1, 0)), _mm_shuffle_ps(bajo, z_y_0, _MM_SHUFFLE(3, 1, 3, 2)), _mm_shuffle_ps(alto, z_y_0, _MM_SHUFFLE(3, 2, 1, 0))};
		inv[3] = _mm_sub_ps(cero, Por(inv, b[3]));
		__m128 mat[4] = {Por(inv, a[0]), Por(inv, a[1]), Por(inv, a[2]), Por(inv, a[3])};
		mat[3] = _mm_add_ps(mat[3], _mm_mul_ps(inv[3], _mm_set1_ps(1.0f)));
		const __m128 dx = SumaFpu(mueve_a, mueve_b, true), dy = SumaFpu(_mm_movehdup_ps(mueve_a), _mm_movehdup_ps(mueve_b), true), dz = SumaFpu(_mm_movehl_ps(mueve_a, mueve_a), _mm_movehl_ps(mueve_b, mueve_b), true);
		const __m128 va = Por(inv, _mm_movelh_ps(_mm_unpacklo_ps(dx, dy), dz)), va2 = _mm_mul_ps(va, va);
		const __m128 largo = _mm_sqrt_ss(_mm_add_ss(_mm_add_ss(va2, _mm_movehdup_ps(va2)), _mm_movehl_ps(va2, va2)));

		uint32_t ciclos = d.dir[K_ENTRA] + d.dir[una ? K_UNA : K_TODAS];
		Maquina otra = m;
		const int64_t tope = std::max(m.libres, AL_MENOS);
		const uint64_t pila_entera = m.r[sp][0];
		const uint32_t valor_uno = Lee<uint32_t>(m.ram + (g + d.dir[UNO]));
		const auto global = [&](int cual) { return m.ram + (g + d.dir[cual]); };
		for (int32_t i = 0; i < cuantas; i++)
		{
			const uint8_t* const e = esfera + i * 20;
			if (filtro && e[17])
			{
				ciclos += d.dir[K_SALTA];
				continue;
			}
			const __m128 c = Tres(e), radio = _mm_load_ss(reinterpret_cast<const float*>(e + 12));
			const __m128 donde = Con(mat, c), r = SumaFpu(radio, largo);
			Deja(g_hit + 36, valor_uno);
			// the question, and the tree's first box open
			Deja<uint32_t>(global(MODO), 1);
			Deja<uint32_t>(global(ARBOL), arbol);
			_mm_storeu_ps(reinterpret_cast<float*>(centro), _mm_insert_ps(donde, r, 0x30));
			Deja<uint16_t>(centro + 16, 0);
			Deja<uint16_t>(global(HAY), 0);
			Deja<uint16_t>(global(CAJAS), 0);
			ciclos += d.dir[filtro ? K_CON_FILTRO : K_SIN_FILTRO] + d.dir[K_PREGUNTA];
			const __m128 c_o = Carga(centro), r3 = _mm_shuffle_ps(c_o, c_o, 0xff);
			const __m128 paso = _mm_mul_ps(_mm_sub_ps(max, min), _mm_castsi128_ps(_mm_set1_epi32(0x3b80807f))), base = _mm_add_ps(min, cero);
			const auto pasos = [&](int de) { return _mm_add_ps(_mm_mul_ps(paso, _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(Lee<int32_t>(nodos + de))))), base); };
			const __m128 corte_min = pasos(0), corte_max = pasos(4);
			const __m128 de_min = _mm_load_ps(reinterpret_cast<const float*>(CUAL[nodos[3] & 7])), de_max = _mm_load_ps(reinterpret_cast<const float*>(CUAL[(nodos[3] >> 3) & 7]));
			const __m128 b_min = _mm_blendv_ps(corte_min, min, de_min), b_max = _mm_blendv_ps(corte_max, max, de_max), a_min = _mm_blendv_ps(min, corte_min, de_min), a_max = _mm_blendv_ps(max, corte_max, de_max);
			uint32_t n = 0;
			if (Esfera(c_o, r3, b_min, b_max))
				Mete(cajas, 0x8000, b_min, b_max), n++, ciclos += d.coste[C_METE];
			if (Esfera(c_o, r3, a_min, a_max))
				Mete(cajas + n * 64, 0, a_min, a_max), n++, ciclos += d.coste[C_METE];
			Deja<uint16_t>(global(CUANTOS), static_cast<uint16_t>(n));
			otra.libres = tope - ciclos;
			const bool acaba = HazChoque(otra, d) == 1; // never 0: all that it needs was looked at above
			ciclos += otra.ciclos;
			if (acaba && U(m, v0) == 0xffff)
			{
				ciclos += d.dir[K_NADA];
				continue;
			}

			// a triangle, or an event is due in the middle of the tree: all that the game's code has on its stack by now
			m.r[sp][0] = pila_entera;
			uint8_t* const p = f + 512;
			const auto entero = [&](int donde_va, uint32_t r_) { std::memcpy(p + donde_va, m.r[r_], 16); };
			const auto ocho = [&](uint32_t donde_va, uint64_t v) { Deja<uint64_t>(p + donde_va, v); Deja<uint64_t>(p + donde_va + 8, 0); };
			Deja<uint64_t>(p + 176, m.r[ra][0]);
			entero(160, fp), entero(144, s7), entero(128, s6), entero(112, s5), entero(96, s4), entero(80, s3), entero(64, s2), entero(48, s1), entero(32, s0);
			Deja<uint32_t>(p + 16, m.f[20]);
			Deja<uint32_t>(p + 348, U(m, a1));
			Deja<uint32_t>(p + 344, U(m, t1));
			std::memset(p + 880, 0, 28);
			Deja(p + 916, valor_uno);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 512), mueve_a);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 496), mueve_b);
			DejaTres(p + 1128, mueve_a);
			DejaTres(p + 1112, mueve_b);
			for (int k = 0; k < 4; k++)
			{
				_mm_storeu_ps(reinterpret_cast<float*>(p + 816 + k * 16), inv[k]);
				_mm_storeu_ps(reinterpret_cast<float*>(p + 752 + k * 16), mat[k]);
			}
			Deja<uint32_t>(p + 764, 0);
			std::memset(p + 1096, 0, 12);
			std::memset(p + 1080, 0, 12);
			std::memset(p + 1064, 0, 12);
			std::memset(p + 720, 0, 12);
			ocho(304, static_cast<uint64_t>(static_cast<int64_t>(cuantas)));
			const uint32_t opciones = Lee<uint32_t>(args + 32);
			ocho(288, opciones & 1);
			ocho(272, opciones & 2);
			ocho(256, opciones & 8);
			ocho(240, static_cast<uint32_t>(i) * 20);
			const __m128 mundo = Con(a, c);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 640), c);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 704), mundo);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 736), _mm_insert_ps(mundo, radio, 0x30));
			_mm_storeu_ps(reinterpret_cast<float*>(p + 672), donde);
			_mm_storeu_ps(reinterpret_cast<float*>(p + 592), _mm_insert_ps(donde, radio, 0x30));
			_mm_storeu_ps(reinterpret_cast<float*>(p + 656), va);
			p[1151] = 0;
			Deja<uint32_t>(p + 1140, 0);
			Deja<uint32_t>(p + 320, 0);
			std::memset(p + 528, 0, 36);
			Deja<uint32_t>(p + 1032, marco + 528);
			Deja<uint32_t>(p + 1036, marco + 540);
			Deja<uint32_t>(p + 1040, marco + 552);
			m.f[20] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(largo)));
			m.r[s0][0] = static_cast<uint32_t>(i);
			Pon(m, s1, modelo_b);
			Pon(m, s2, Lee<uint32_t>(args + 40));
			m.r[s3][0] = m.r[t2][0];
			m.r[s4][0] = m.r[a3][0];
			Pon(m, s5, modelo_a);
			m.r[s6][0] = m.r[s7][0] = 0;
			m.r[fp][0] = m.r[a0][0];
			Pon(m, sp, marco);
			m.ciclos = ciclos;
			if (acaba)
				return d.pc + TRIANGULO * 4;
			// and the two calls it's in: the question's and the tree's
			entero(-32, s0);
			Deja<uint64_t>(p - 16, d.pc + TRIANGULO * 4);
			Deja<uint64_t>(p - 48, d.dir[PREGUNTA] + SIGUE_PREGUNTA * 4);
			Pon(m, s0, arbol);
			Pon(m, sp, marco - 48);
			m.ciclos = ciclos - d.dir[K_VUELVE];
			return d.dir[EL_ARBOL] + LAZO_ARBOL * 4;
		}
		Deja(g_hit + 36, valor_uno);
		m.r[v0][0] = 0;
		m.ciclos = ciclos + d.dir[K_SALE];
		return 1;
	}
} // namespace ForjaMano
