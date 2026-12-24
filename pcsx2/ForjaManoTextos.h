// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: the small work with text and names. A path ("one/two/three") is gone through piece by piece: a walker of
// 12 bytes has where it is and up to eight separators; one function copies the piece that starts there, another one moves on to the next.
// Besides them, the search of a number in a sorted table of ranges: which place of a big list it is at (not in use, see there).
// The game compares each letter with the eight separators one at a time (some 160 cycles a letter): here 16 letters at once.
// Only integers. Everything has to be in the RAM's plain addresses (0 to 32 MB): anything else is left to the game's code.
#pragma once

#include "ForjaMano.h"

#include <initializer_list>
#include <smmintrin.h>

namespace ForjaMano::textos
{
	constexpr uint32_t MEGAS_32 = 0x2000000;
	constexpr uint32_t LARGO = 256; // letters; a longer piece is left to the game

	static inline bool Fuera(uint32_t a, uint32_t n) { return a > MEGAS_32 - n; }
	static inline bool Pisa(uint32_t a, uint32_t na, uint32_t b, uint32_t nb) { return a - b < nb || b - a < na; } // they share a byte
	// A long one with an event due before its end: better the game's code, that stops for it.
	static inline bool Tarde(const Maquina& m, uint32_t ciclos) { return ciclos >= 4000 && static_cast<int64_t>(ciclos) >= m.libres; }

	// What one block of the recompiler takes: some stretches of the function at pc, one after another with the branches between them not taken.
	struct Tramo { int de, a; };
	static inline uint32_t Bloque(const Codigo& c, uint32_t pc, std::initializer_list<Tramo> tramos)
	{
		uint32_t octavos = 0;
		for (const Tramo& t : tramos)
			for (int i = t.de; i <= t.a; i++)
				if (const uint32_t* const w = c.lee(pc + 4 * i, 1))
					octavos += c.ciclos(*w);
		return c.escala(octavos);
	}

	// The separators of a walker: two and six zeros (so the end of the text is one too), the only way the game uses it.
	struct Separadores
	{
		uint32_t uno, dos;
		explicit Separadores(uint32_t letras) : uno(letras & 0xff), dos(letras >> 8) {}
		uint32_t cual(uint32_t c) const { return c == uno ? 0 : c == dos ? 1 : c == 0 ? 2 : 3; } // its place among the eight; 3: none
		// How many letters until one of them, or LARGO if there are more. Reads up to LARGO bytes.
		uint32_t busca(const uint8_t* s) const
		{
			const __m128i cero = _mm_setzero_si128(), a = _mm_shuffle_epi8(_mm_cvtsi32_si128(static_cast<int>(uno)), cero), b = _mm_shuffle_epi8(_mm_cvtsi32_si128(static_cast<int>(dos)), cero);
			for (uint32_t i = 0; i < LARGO; i += 16)
			{
				const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + i));
				if (const int bits = _mm_movemask_epi8(_mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, a), _mm_cmpeq_epi8(v, b)), _mm_cmpeq_epi8(v, cero))))
					return i + static_cast<uint32_t>(__builtin_ctz(static_cast<unsigned>(bits)));
			}
			return LARGO;
		}
	};

	// ---- on to the next piece ----
	// If it is at a separator, past all of them; if not, to the next one and past all of them. The end of the text stops it. v0: which of the two.
	inline constexpr uint32_t PASO_1 = 0x27bdffe0u, PASO_2 = 0xffbf0010u;
	// _0, _1, _2: the search among the eight ends in that place
	enum CostePaso { P_YA_0, P_YA_1, P_YA_2, P_VA_0, P_VA_1, P_VA_2, P_LETRA, P_SEP_0, P_SEP_1, P_SEP_2, P_SEP_NO };

	inline bool EsPaso(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma s, x;
		if (!c.es(pc, 31, 0x379c1dc65d2858dcull, s) || s.n != 3 || s.dir[0] != s.dir[2] || !c.es(s.dir[1], 24, 0xa06bfac80f92eff0ull, x) || !c.es(s.dir[0], 24, 0xecbd00368b92eff0ull, x))
			return false;
		const uint32_t letras = s.dir[1], seps = s.dir[0]; // the two of them have the same shape
		const uint32_t mira = c.coste(pc, 13, 15), otra = c.coste(pc, 8, 10), mira_l = c.coste(letras, 13, 15), otra_l = c.coste(letras, 8, 10);
		const uint32_t entra = c.coste(pc, 0, 7), a_seps = c.coste(seps, 0, 1);
		for (uint32_t k = 0; k < 3; k++)
		{
			const uint32_t busca = (k + 1) * mira_l + k * otra_l + Bloque(c, letras, {{8, 9}, {11, 12}});
			d.coste[P_YA_0 + k] = entra + (k + 1) * mira + k * otra + Bloque(c, pc, {{8, 9}, {11, 12}}) + Bloque(c, pc, {{17, 17}, {19, 20}}) + c.coste(pc, 21, 22) + c.coste(pc, 28, 30) + a_seps;
			d.coste[P_VA_0 + k] = entra + 8 * (mira + otra) + Bloque(c, pc, {{13, 14}, {16, 18}}) + c.coste(pc, 23, 24) + c.coste(letras, 0, 1) + c.coste(letras, 4, 7) + busca + c.coste(letras, 17, 18) +
			                       c.coste(letras, 22, 23) + c.coste(pc, 25, 26) + c.coste(pc, 27, 30) + a_seps;
			// the third one is the end of the text
			d.coste[P_SEP_0 + k] = busca + (k < 2 ? c.coste(seps, 2, 7) + c.coste(seps, 17, 21) : c.coste(seps, 4, 7) + Bloque(c, seps, {{17, 20}, {22, 23}}));
		}
		d.coste[P_LETRA] = c.coste(letras, 2, 7) + 8 * (mira_l + otra_l) + Bloque(c, letras, {{13, 14}, {16, 21}});
		d.coste[P_SEP_NO] = c.coste(seps, 4, 7) + 8 * (mira_l + otra_l) + Bloque(c, seps, {{13, 14}, {16, 18}}) + c.coste(seps, 22, 23);
		return true;
	}

	inline uint32_t HazPaso(Maquina& m, const Datos& d)
	{
		const uint32_t a = U(m, a0), marco = U(m, sp) - 32;
		if ((a & 3) || Fuera(a, 12) || Fuera(marco, 32))
			return 0;
		const uint32_t texto = Lee<uint32_t>(m.ram + a);
		const uint64_t ocho = Lee<uint64_t>(m.ram + a + 4);
		if (Fuera(texto, LARGO) || (ocho >> 16))
			return 0;
		const uint8_t* const s = m.ram + texto;
		const Separadores sep(static_cast<uint32_t>(ocho));
		uint32_t n = sep.busca(s);
		if (n >= LARGO)
			return 0;
		const bool ya = n == 0;
		uint32_t k = sep.cual(s[n]), ciclos = ya ? d.coste[P_YA_0 + k] : d.coste[P_VA_0 + k] + n * d.coste[P_LETRA];
		for (;;)
		{
			ciclos += d.coste[P_SEP_0 + k];
			if (k == 3 || s[n] == 0)
				break;
			if (++n >= LARGO)
				return 0;
			k = sep.cual(s[n]);
		}
		// the text over the walker's place in it, or any of them just under the stack
		if (Pisa(texto, n + 1, a, 4) || Pisa(texto, n + 1, marco, 32) || Pisa(a, 12, marco, 32) || Tarde(m, ciclos))
			return 0;
		if (n)
			Deja<uint32_t>(m.ram + a, texto + n);
		m.r[v0][0] = ya;
		m.ciclos = ciclos;
		return 1;
	}

	// ---- a copy of the piece ----
	// From where the walker is up to a separator, as a text of its own. One that doesn't fit in the room given is cut, and then the answer is 0.
	inline constexpr uint32_t PIEZA_1 = 0x27bdffc0u, PIEZA_2 = 0x310c00ffu;
	// The bytes are copied one by one, or from 32 of them and with both at a multiple of 16 by 32, by 8 and one by one
	enum CostePieza { Z_YA_0, Z_YA_1, Z_YA_2, Z_VA_0, Z_VA_1, Z_VA_2, Z_LETRA, Z_CORTA, Z_1, Z_LARGA, Z_ALINEADA, Z_32, Z_8 };

	inline bool EsPieza(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma s, x;
		if (!c.es(pc, 69, 0xe008af3cd79fbc94ull, s) || s.n != 1 || !c.es(s.dir[0], 44, 0x4182f5c79ee46fc8ull, x))
			return false;
		const uint32_t copia = s.dir[0], mira = c.coste(pc, 20, 22), otra = c.coste(pc, 15, 17), mira_l = c.coste(pc, 41, 43), otra_l = c.coste(pc, 36, 38), letra = c.coste(pc, 29, 35);
		const uint32_t siempre = c.coste(pc, 0, 14) + c.coste(pc, 57, 59) + c.coste(pc, 60, 68) + c.coste(copia, 0, 3) + c.coste(copia, 31, 34) + c.coste(copia, 42, 43);
		for (uint32_t k = 0; k < 3; k++) // the third one is the end of the text
		{
			const uint32_t sale = k < 2 ? Bloque(c, pc, {{47, 47}, {49, 49}, {51, 54}}) : c.coste(pc, 47, 48) + c.coste(pc, 52, 54);
			const uint32_t sale_l = k < 2 ? Bloque(c, pc, {{45, 47}, {49, 49}, {51, 54}}) : c.coste(pc, 45, 48) + c.coste(pc, 52, 54);
			d.coste[Z_YA_0 + k] = siempre + (k + 1) * mira + k * otra + Bloque(c, pc, {{15, 16}, {18, 19}}) + c.coste(pc, 24, 28) + sale;
			d.coste[Z_VA_0 + k] = siempre + 8 * (mira + otra) + Bloque(c, pc, {{20, 21}, {23, 28}}) + Bloque(c, pc, {{47, 47}, {49, 50}}) +
			                       letra + (k + 1) * mira_l + k * otra_l + Bloque(c, pc, {{36, 37}, {39, 40}}) + sale_l;
		}
		d.coste[Z_LETRA] = letra + 8 * (mira_l + otra_l) + Bloque(c, pc, {{41, 42}, {44, 47}, {49, 50}});
		d.coste[Z_CORTA] = c.coste(pc, 52, 59) - c.coste(pc, 52, 54) - c.coste(pc, 57, 59);
		d.coste[Z_1] = c.coste(copia, 35, 41);
		d.coste[Z_LARGA] = c.coste(copia, 4, 7);
		d.coste[Z_ALINEADA] = c.coste(copia, 8, 8) + c.coste(copia, 20, 22);
		d.coste[Z_32] = c.coste(copia, 9, 19);
		d.coste[Z_8] = c.coste(copia, 23, 29);
		return true;
	}

	inline uint32_t HazPieza(Maquina& m, const Datos& d)
	{
		const uint32_t eso = U(m, a0) + 4, texto = U(m, a1), destino = U(m, a2), marco = U(m, sp) - 64;
		const uint64_t sitio = m.r[a3][0];
		// always asked for with the walker's separators and no other
		if (Fuera(eso, 8) || Fuera(texto, LARGO) || Fuera(destino, LARGO) || Fuera(marco, 64) || sitio - 1 >= 0x7fffffffu || (U(m, t0) & 0xff) || m.r[t1][0] == 0)
			return 0;
		const uint64_t ocho = Lee<uint64_t>(m.ram + eso);
		if (ocho >> 16)
			return 0;
		const uint8_t* const s = m.ram + texto;
		uint8_t* const a_donde = m.ram + destino;
		const Separadores sep(static_cast<uint32_t>(ocho));
		const uint32_t largo = sep.busca(s);
		if (largo >= LARGO)
			return 0;
		const uint32_t k = sep.cual(s[largo]);
		uint32_t n = largo, ciclos = largo ? d.coste[Z_VA_0 + k] + (largo - 1) * d.coste[Z_LETRA] : d.coste[Z_YA_0 + k];
		const bool cabe = largo < sitio;
		if (!cabe)
		{
			n = static_cast<uint32_t>(sitio) - 1;
			ciclos += d.coste[Z_CORTA];
		}
		uint32_t sueltos = n;
		if (n >= 32)
		{
			ciclos += d.coste[Z_LARGA];
			if (((texto | destino) & 15) == 0)
			{
				ciclos += d.coste[Z_ALINEADA] + (n >> 5) * d.coste[Z_32] + ((n >> 3) & 3) * d.coste[Z_8];
				sueltos = n & 7;
			}
		}
		ciclos += sueltos * d.coste[Z_1];
		if (Pisa(destino, n + 1, texto, n + 1) || Pisa(destino, n + 1, marco, 64) || Pisa(texto, largo + 1, marco, 64) || Pisa(eso, 8, marco, 64) || Tarde(m, ciclos))
			return 0;
		if (n >= 16)
		{
			for (uint32_t i = 0; i + 16 < n; i += 16)
				_mm_storeu_si128(reinterpret_cast<__m128i*>(a_donde + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + i)));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(a_donde + n - 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + n - 16)));
		}
		else if (n >= 8)
		{
			Deja(a_donde, Lee<uint64_t>(s));
			Deja(a_donde + n - 8, Lee<uint64_t>(s + n - 8));
		}
		else if (n >= 4)
		{
			Deja(a_donde, Lee<uint32_t>(s));
			Deja(a_donde + n - 4, Lee<uint32_t>(s + n - 4));
		}
		else
		{
			for (uint32_t i = 0; i < n; i++)
				a_donde[i] = s[i];
		}
		a_donde[n] = 0;
		m.r[v0][0] = cabe ? m.r[a2][0] : 0;
		m.ciclos = ciclos;
		return 1;
	}

	// ---- a number in a table of ranges ----
	// Tested, but not in ForjaManoTabla.h: the search is short, and in the bench it only takes a quarter of the time away.
	// A range: its first number, how many, and what to add to one of them (16 bits each); in order. The last number asked for is kept with its answer.
	inline constexpr uint32_t RANGO_1 = 0x27bdffe0u, RANGO_2 = 0xffbf0010u, LUGAR_1 = 0x27bdfff0u, LUGAR_2 = 0xffbf0000u;
	enum DireccionRango { R_ULTIMO, R_RESPUESTA, R_CUANTOS, R_TABLA, R_LISTA }; // from gp, but for the two last
	enum CosteRango { G_LUGAR, G_REPITE, G_ANTES, G_DESPUES, G_IGUAL, G_NINGUNO, G_PRIMERO, G_FUERA, G_DENTRO };

	static inline bool EsBusca(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma s, b, x;
		if (!c.es(pc, 47, 0x85aadf2d5dee55f8ull, s) || s.n != 8 || s.dir[5] != s.dir[0] || s.dir[7] != s.dir[1] || s.dir[4] != s.dir[3] + 2 || s.dir[6] != s.dir[3] + 4 || (s.dir[3] & 1) || Fuera(s.dir[3], 65536 * 6))
			return false;
		const uint32_t entre = s.dir[2]; // it gives the number, the table and how to compare to the search by halves
		if (!c.es(entre, 14, 0x046fcd33bc9df993ull, b) || b.n != 4 || b.dir[1] != s.dir[3] || !c.es(b.dir[2], 50, 0xdd8c4bc10e8f7825ull, x) || !c.es(b.dir[3], 4, 0xe9010363c9a55bf4ull, x))
			return false;
		const uint32_t parte = b.dir[2], compara = b.dir[3];
		d.dir[R_ULTIMO] = s.dir[0];
		d.dir[R_RESPUESTA] = s.dir[1];
		d.dir[R_CUANTOS] = b.dir[0];
		d.dir[R_TABLA] = s.dir[3];
		d.coste[G_REPITE] = Bloque(c, pc, {{0, 5}, {7, 8}}) + c.coste(pc, 43, 46);
		const uint32_t entra = c.coste(pc, 0, 6) + c.coste(pc, 9, 10) + c.coste(entre, 0, 10) + c.coste(parte, 0, 15) + c.coste(parte, 33, 34) + c.coste(entre, 11, 13);
		const uint32_t mirada = c.coste(parte, 16, 20) + c.coste(compara, 0, 3), no_esta = Bloque(c, pc, {{11, 11}, {13, 16}, {18, 32}});
		d.coste[G_ANTES] = mirada + c.coste(parte, 21, 22) + c.coste(parte, 28, 29) + c.coste(parte, 33, 34);
		d.coste[G_DESPUES] = mirada + c.coste(parte, 21, 22) + Bloque(c, parte, {{28, 28}, {30, 34}});
		d.coste[G_IGUAL] = entra + mirada + c.coste(parte, 21, 27) + c.coste(parte, 41, 49) + c.coste(pc, 11, 12) + Bloque(c, pc, {{16, 16}, {18, 32}});
		d.coste[G_NINGUNO] = entra - c.coste(parte, 33, 34) + Bloque(c, parte, {{33, 33}, {35, 49}}) + no_esta;
		d.coste[G_PRIMERO] = Bloque(c, pc, {{11, 11}, {13, 17}}) + c.coste(pc, 43, 46) - no_esta;
		d.coste[G_FUERA] = c.coste(pc, 33, 35) + c.coste(pc, 43, 46);
		d.coste[G_DENTRO] = c.coste(pc, 36, 46);
		return true;
	}

	// The place of the number in a0, or -1; false: left to the game. "abajo": what the game uses of the stack.
	static inline bool Busca(Maquina& m, const Datos& d, uint32_t abajo, uint32_t& lugar, uint32_t& ciclos)
	{
		const uint32_t g = U(m, gp);
		if ((g & 1) || g - 0x10000 >= MEGAS_32 - 0x20000 || Fuera(U(m, sp) - abajo, abajo))
			return false;
		uint8_t *const ultimo = m.ram + (g + d.dir[R_ULTIMO]), *const respuesta = m.ram + (g + d.dir[R_RESPUESTA]);
		const uint64_t cual = m.r[a0][0];
		if (Lee<uint16_t>(ultimo) == cual)
		{
			ciclos += d.coste[G_REPITE];
			lugar = Lee<uint16_t>(respuesta);
			return true;
		}
		// by halves, in the same places as the game: the same answer and the same time even if the table isn't in order
		const uint8_t *const tabla = m.ram + d.dir[R_TABLA], *e = tabla;
		const uint32_t llave = static_cast<uint32_t>(cual) & 0xffff;
		uint32_t n = Lee<uint16_t>(m.ram + (g + d.dir[R_CUANTOS])), miradas = 0, despues = 0;
		while (n)
		{
			const uint8_t* const medio = e + (n >> 1) * 6;
			const uint32_t v = Lee<uint16_t>(medio);
			if (v == llave)
			{
				ciclos += d.coste[G_IGUAL] - d.coste[G_NINGUNO];
				e = medio + 6;
				break;
			}
			const uint32_t mayor = llave > v;
			e = mayor ? medio + 6 : e;
			n = (n - mayor) >> 1;
			despues += mayor;
			miradas++;
		}
		ciclos += d.coste[G_NINGUNO] + miradas * d.coste[G_ANTES] + despues * (d.coste[G_DESPUES] - d.coste[G_ANTES]);
		lugar = 0xffffffffu;
		if (e == tabla) // before the first one
		{
			ciclos += d.coste[G_PRIMERO];
			return true;
		}
		e -= 6; // the one it is in, if it is in any
		if (static_cast<int64_t>(cual) >= static_cast<int64_t>(Lee<uint16_t>(e)) + Lee<uint16_t>(e + 2))
		{
			ciclos += d.coste[G_FUERA];
			return true;
		}
		ciclos += d.coste[G_DENTRO];
		lugar = static_cast<uint32_t>(cual) + static_cast<uint32_t>(static_cast<int32_t>(Lee<int16_t>(e + 4)));
		Deja<uint16_t>(ultimo, static_cast<uint16_t>(cual));
		Deja<uint16_t>(respuesta, static_cast<uint16_t>(lugar));
		return true;
	}

	inline bool EsRango(const Codigo& c, uint32_t pc, Datos& d) { return EsBusca(c, pc, d); }

	inline uint32_t HazRango(Maquina& m, const Datos& d)
	{
		uint32_t lugar, ciclos = 0;
		if (!Busca(m, d, 192, lugar, ciclos))
			return 0;
		Pon(m, v0, lugar);
		m.ciclos = ciclos;
		return 1;
	}

	// The same, and the address of that place of the list (12 bytes each).
	inline bool EsLugar(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma s;
		if (!c.es(pc, 13, 0x9e88d5d89bca7ef9ull, s) || s.n != 2 || !EsBusca(c, s.dir[0], d))
			return false;
		d.dir[R_LISTA] = s.dir[1];
		d.coste[G_LUGAR] = c.coste(pc, 0, 3) + c.coste(pc, 4, 12);
		return true;
	}

	inline uint32_t HazLugar(Maquina& m, const Datos& d)
	{
		uint32_t lugar, ciclos = d.coste[G_LUGAR];
		if (!Busca(m, d, 208, lugar, ciclos))
			return 0;
		Pon(m, v0, d.dir[R_LISTA] + lugar * 12);
		m.ciclos = ciclos;
		return 1;
	}
} // namespace ForjaMano::textos
