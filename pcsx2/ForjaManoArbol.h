// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: a game's tree of actions. Each node has its name's key (the 31-bit hash of the text in capital letters),
// its parent, and its children (the first one in the node, the others in an array); some nodes only stand for another one. Two searches:
//  - Camino: the node that a path such as "/a/b/c" or "../b" leads to. The game takes the hash of the piece of text again for each child that it
//    looks at (127,000 cycles of the PS2 a call); here it is taken once.
//  - Busca: is a tracker (or, in turn, one of those in its list) on a node with this key, or under one?
// The game asks the nodes through their tables of functions: only the ones known by their fingerprints are answered here, the rest is the game's.
// Whole numbers only: neither COP1 nor the VU0.
#pragma once

#include "ForjaMano.h"

#include <algorithm>
#include <bit>
#include <smmintrin.h>

namespace ForjaMano
{
	namespace arbol
	{
		constexpr uint32_t RAM = 0x2000000, FALLO = ~0u;

		// A function that the nodes' tables point to: what it does and what it costs. Found the first time it is seen, by its fingerprint.
		enum Que : uint8_t { RARA, CLAVE, CLAVE_OTRO, PADRE, PADRE_DE, CUANTOS_16, CUANTOS_24, NADA, CUANTOS_OTRO, HIJO_16, HIJO_24, HIJO_OTRO, ES_UN };
		struct alignas(64) Conocida // one line of the cache each
		{
			uint32_t pc;
			Que que;
			uint8_t niveles; // ES_UN: the class and the ones over it, each with its number (and whether it has one already)
			int16_t hay[6], cual[6];
			uint32_t coste[8];
		};
		// What the table of functions of a kind of node said the last time: it holds while it still points to the same functions.
		struct alignas(64) Nodo
		{
			uint32_t tabla, clave, padre; // the table, and the functions that say its key and its parent
			uint32_t c_clave, c_padre;
			Que es_clave, es_padre;
			const Conocida* de; // PADRE_DE
		};
		struct Todas
		{
			Codigo c;
			Conocida t[64]; // by the address: there, or in the next place that was free
			Nodo n[32];
			void olvida()
			{
				std::memset(t, 0, sizeof t);
				std::memset(n, 0, sizeof n);
			}
		};
		inline Todas s_todas;

		struct Ve // the cycles of one of them, from an instruction to another
		{
			const Codigo& c;
			uint32_t pc;
			uint32_t operator()(int de, int a) const { return c.coste(pc, de, a); }
		};

		inline void Reconoce(Conocida& k, uint32_t pc)
		{
			const Codigo& c = s_todas.c;
			k = {pc, RARA, 0, {}, {}, {}};
			if (pc < 0x1000 || pc >= RAM - 1024)
				return;
			const Ve v{c, pc};
			Firma s, x;
			const auto es = [&](int n, uint64_t h) { return c.es(pc, n, h, s); };
			if (es(2, 0x4a4dca41278896cdull)) k.que = CLAVE;
			else if (es(2, 0x4a4dbd906f888269ull)) k.que = PADRE;
			else if (es(2, 0x4a4db5906f8874d1ull)) k.que = CUANTOS_16;
			else if (es(2, 0x4a4d9d906f884c09ull)) k.que = CUANTOS_24;
			else if (es(2, 0xc85da57f29bd87eeull)) k.que = NADA;
			if (k.que != RARA)
				k.coste[0] = v(0, 1);
			else if (es(23, 0xc7901531978d8de7ull))
			{
				k.que = CLAVE_OTRO;
				k.coste[0] = v(0, 4) + v(5, 8) + v(9, 10) + v(21, 22);
			}
			else if (es(12, 0xe24370e4664c2f88ull) || es(12, 0x29925e9dd4c88144ull))
			{
				k.que = s.h == 0xe24370e4664c2f88ull ? CUANTOS_OTRO : HIJO_OTRO;
				k.coste[0] = v(0, 4) + v(5, 8) + v(9, 11);
				k.coste[1] = v(0, 4) + v(9, 11); // there is no other one
			}
			else if ((es(8, 0x02853744044ab18dull) || es(8, 0x903049a8ed6c3735ull)) && c.es(s.dir[0], 10, 0xa76f892c0475f06aull, x))
			{
				const Ve w{c, s.dir[0]};
				k.que = s.h == 0x02853744044ab18dull ? HIJO_16 : HIJO_24;
				k.coste[0] = v(0, 3) + w(0, 1) + w(2, 4) + w(8, 9) + v(4, 7); // the first child
				k.coste[1] = v(0, 3) + w(0, 1) + w(5, 9) + v(4, 7);
			}
			else if (es(39, 0xf373792f50ad3e3full) && s.dir[1] == s.dir[2] && c.es(s.dir[1], 4, 0x185ea5a04bffa71aull, x))
			{
				const uint32_t par = c.coste(s.dir[1], 0, 3);
				k.que = PADRE_DE;
				k.hay[0] = static_cast<int16_t>(s.dir[0]);
				k.coste[0] = v(0, 9);
				k.coste[1] = v(10, 13);
				k.coste[2] = v(11, 13);
				k.coste[3] = v(14, 15) + v(32, 38);
				k.coste[4] = v(16, 17) + v(28, 30);
				k.coste[5] = v(18, 19) + par + v(20, 22);
				k.coste[6] = v(28, 30);
				k.coste[7] = v(23, 25) + par + v(26, 27) + v(32, 38);
			}
			else
			{
				static constexpr struct { int n; uint64_t h; } CLASES[] = {{29, 0xd8aa206e8148a021ull}, {42, 0xa6bbe0d16dc40b10ull}, {56, 0x3c3286da27d1986full}, {70, 0x09616eb1bdfb7294ull}};
				for (int i = 0; i < 4; i++)
				{
					if (!es(CLASES[i].n, CLASES[i].h))
						continue;
					k.que = ES_UN;
					k.niveles = static_cast<uint8_t>(i + 2);
					for (int j = 0; j < k.niveles; j++)
					{
						k.hay[j] = static_cast<int16_t>(s.dir[7 * j]);
						k.cual[j] = static_cast<int16_t>(s.dir[7 * j + 1]);
						const int a = j == 0 ? 0 : 3 + 13 * j; // its piece: has it a number, take one, compare
						k.coste[j] = (j ? k.coste[j - 1] : 0) + (j == 0 ? v(0, 2) + v(10, 13) : j + 1 < k.niveles ? v(a, a + 1) + v(a + 9, a + 10) : v(a, a + 1) + v(a + 9, CLASES[i].n - 1));
					}
					k.coste[6] = v(14, 15) + v(CLASES[i].n - 2, CLASES[i].n - 1); // it was one of them, before the last
					break;
				}
			}
		}
		inline const Conocida& Mira(uint32_t pc)
		{
			uint32_t i = pc >> 4; // functions start at 16 bytes
			for (int n = 0; n < 64; n++, i++)
			{
				Conocida& k = s_todas.t[i & 63];
				if (k.pc == pc)
					return k;
				if (k.pc == 0)
				{
					Reconoce(k, pc);
					return k;
				}
			}
			s_todas.olvida(); // so many different ones: again from the start
			Reconoce(s_todas.t[i & 63], pc);
			return s_todas.t[i & 63];
		}
		inline void Olvida(const Codigo& c) // the code may be another one: at each "Es"
		{
			s_todas.c = c;
			s_todas.olvida();
		}

		// Plain RAM only (the nodes live there), and never through a null pointer: the game may have run out of memory for an array.
		// (An address that isn't of a whole word is a big number once turned.)
		inline bool Vale(uint32_t a, uint32_t n) { return std::rotr(a - 0x1000u, 2) < (RAM - 0x1000u - n) >> 2; }
		inline uint32_t W(const Maquina& m, uint32_t a) { return Lee<uint32_t>(m.ram + a); }
		inline const Conocida& Metodo(const Maquina& m, uint32_t nodo, uint32_t cual) // of a node that is all right
		{
			const uint32_t t = W(m, nodo);
			static constexpr Conocida NINGUNA{};
			return Vale(t, 112) ? Mira(W(m, t + cual)) : NINGUNA;
		}
		enum Tabla : uint32_t { T_ES_UN = 8, T_CLAVE = 16, T_CUANTOS = 52, T_HIJO = 56, T_PADRE = 60 };

		inline const Nodo& Estudia(const Maquina& m, uint32_t tabla)
		{
			static constexpr Nodo NINGUNO{};
			if (!Vale(tabla, 112))
				return NINGUNO;
			const Conocida k = Mira(W(m, tabla + T_CLAVE)); // a copy: the next one may empty the table
			const Conocida& p = Mira(W(m, tabla + T_PADRE));
			Nodo& v = s_todas.n[(tabla >> 4) & 31];
			v = {tabla, W(m, tabla + T_CLAVE), W(m, tabla + T_PADRE), k.coste[0], p.coste[0], k.que, p.que, &p};
			return v;
		}
		inline const Nodo& Mira_nodo(const Maquina& m, uint32_t nodo) // a node that is all right
		{
			const uint32_t tabla = W(m, nodo);
			const Nodo& v = s_todas.n[(tabla >> 4) & 31];
			return v.tabla == tabla && W(m, tabla + T_CLAVE) == v.clave && W(m, tabla + T_PADRE) == v.padre ? v : Estudia(m, tabla);
		}

		// The key of a node. False: unknown.
		inline bool Clave(const Maquina& m, uint32_t nodo, const Nodo& v, uint32_t& clave, uint32_t& ciclos)
		{
			ciclos += v.c_clave;
			if (v.es_clave == CLAVE_OTRO)
			{
				nodo = W(m, nodo + 12);
				if (!Vale(nodo, 64))
					return false;
				const Conocida& k = Metodo(m, nodo, T_CLAVE);
				ciclos += k.coste[0];
				clave = W(m, nodo + 8);
				return k.que == CLAVE;
			}
			clave = W(m, nodo + 8);
			return v.es_clave == CLAVE;
		}

		// Its parent; the nodes that hang from several have a list of them, each one with the number of a branch ("de": the one it is asked from). FALLO: unknown.
		inline uint32_t Padre(const Maquina& m, uint32_t nodo, const Nodo& v, uint32_t de, uint32_t& ciclos)
		{
			ciclos += v.c_padre;
			if (v.es_padre == PADRE)
				return W(m, nodo + 4);
			if (v.es_padre != PADRE_DE)
				return FALLO;
			const Conocida& k = *v.de;
			ciclos += k.coste[de == ~0u ? 1 : 2];
			if (de == ~0u)
				de = Lee<uint32_t>(m.ram + U(m, gp) + k.hay[0]);
			if (de == ~0u)
			{
				ciclos += k.coste[3];
				return W(m, nodo + 4);
			}
			const uint32_t lista = W(m, nodo + 44), n = W(m, nodo + 52);
			ciclos += k.coste[4];
			if (n > 4096 || (n && !Vale(lista, n * 8 + 8)))
				return FALLO;
			uint32_t i = 0;
			for (const __m128i cual = _mm_set1_epi32(static_cast<int>(de)); i < n; i += 2)
			{
				const __m128i dos = _mm_loadu_si128(reinterpret_cast<const __m128i*>(m.ram + lista + 8 * i)); // two of them, with one too many at the end of an odd list
				if (const int si = _mm_movemask_epi8(_mm_cmpeq_epi32(dos, cual)) & 0x0f0f)
				{
					i += (si & 0xff) == 0;
					break;
				}
			}
			ciclos += std::min(i, n) * (k.coste[5] + k.coste[6]);
			if (i < n)
			{
				ciclos += k.coste[5] + k.coste[7];
				return W(m, lista + 8 * i + 4);
			}
			ciclos += k.coste[3];
			return W(m, nodo + 4);
		}

		// ---- Camino ----
		struct Barrido // is this letter a separator? The game looks through its eight: the cycles if it is the first, the second, the text's end or none
		{
			uint32_t es[3], no;
			void pon(uint32_t mira, uint32_t lee, uint32_t si, uint32_t ninguno)
			{
				for (uint32_t i = 0; i < 3; i++)
					es[i] = (i + 1) * (mira + lee) + si;
				no = 8 * (mira + lee) + mira + ninguno;
			}
		};
		struct CostesCamino
		{
			uint32_t entra[2], raiz[2], raiz_sigue, punto, puntos; // without or with a node; then what the path starts with
			uint32_t igual_ini, igual_si, igual_no, igual_fin;
			Barrido igual, salta, pasa, copia;
			uint32_t salta_ini, salta_mas, salta_fin, sigue;
			uint32_t cabeza, sale[2], pieza, copia_fin[2], copiada; // copia_fin: at a separator, at the text's end
			uint32_t arriba, baja, hijo, sin, con, hallado, prueba, fuera[2];
			uint32_t clave, clave_16, clave_resto, clave_letra, minuscula;
		};
		inline CostesCamino s_camino;
		// Where the game's code goes on: at a piece of the path, or at the test before a child.
		enum Camino : uint32_t { P_PIEZA = 137, P_HIJO = 127, MARCO = 464, TEXTO = 384, PIEZA = 128 };
		enum DirCamino { D_DE, D_SEP, D_PUNTO, D_PUNTOS, D_RAIZ, D_NOMBRE, D_LETRAS };

		struct Sitio // where the search is
		{
			uint32_t texto; // what is left of the path
			uint32_t nodo, de; // the node, and the number of the root's branch it came through
			uint32_t i = 0, n = 0; // the child it is at, of how many
			bool dentro = false; // it stopped among the children
		};

		inline bool EsSep(const uint8_t* sep, uint8_t c, int& cual)
		{
			cual = c == sep[0] ? 0 : c == sep[1] ? 1 : 2;
			return cual < 2 || c == 0;
		}
		inline uint32_t Letras(const Maquina& m, const uint8_t* sep, uint32_t texto, int& cual)
		{
			uint32_t n = 0;
			while (!EsSep(sep, m.ram[texto + n], cual))
				n++;
			return n;
		}
		// The game's separators (two of them), its "." and its "..": as they are always?
		inline bool Conocidos(const Maquina& m, const Datos& d)
		{
			const uint8_t* const g = m.ram + U(m, gp);
			const uint8_t *const sep = g + static_cast<int32_t>(d.dir[D_SEP]), *const punto = g + static_cast<int32_t>(d.dir[D_PUNTO]), *const puntos = g + static_cast<int32_t>(d.dir[D_PUNTOS]);
			return sep[0] && sep[1] && !sep[2] && punto[0] == '.' && !punto[1] && puntos[0] == '.' && puntos[1] == '.' && !puntos[2];
		}
		// Past the separators.
		inline void Salta(const Maquina& m, const uint8_t* sep, uint32_t& texto, uint32_t& ciclos)
		{
			const CostesCamino& c = s_camino;
			ciclos += c.salta_ini;
			for (int cual; EsSep(sep, m.ram[texto], cual); texto++)
			{
				ciclos += c.salta.es[cual];
				if (cual == 2) // the end
				{
					ciclos += c.salta_fin;
					return;
				}
				ciclos += c.salta_mas;
			}
			ciclos += c.salta.no + c.salta_fin;
		}
		// To the next piece: past n letters (cual: the separator there) and the separators.
		inline void Sigue(const Maquina& m, const uint8_t* sep, uint32_t& texto, uint32_t n, int cual, uint32_t& ciclos)
		{
			const CostesCamino& c = s_camino;
			texto += n;
			ciclos += c.sigue + n * c.pasa.no + c.pasa.es[cual];
			Salta(m, sep, texto, ciclos);
		}

		// It leaves half way: the registers and the frame as the game's code has them there.
		inline uint32_t A_medias(Maquina& m, const Sitio& s, const uint8_t* sep, uint32_t inicio, uint32_t letras, bool con_marco, uint32_t a)
		{
			uint8_t* const f = m.ram + (con_marco ? U(m, sp) : U(m, sp) - MARCO);
			if (!con_marco)
			{
				Deja<uint64_t>(f + 112, m.r[ra][0]);
				for (int r = 0; r < 7; r++)
					std::memcpy(f + 16 * r, m.r[s0 + r], 16);
				Deja<uint32_t>(f + TEXTO + 4, sep[0] | sep[1] << 8);
				Deja<uint32_t>(f + TEXTO + 8, 0);
				Deja<uint32_t>(f + TEXTO + 12, inicio);
				Deja<uint32_t>(f + TEXTO + 16, 0);
				Pon(m, sp, U(m, sp) - MARCO);
			}
			Deja<uint32_t>(f + TEXTO, s.texto);
			Pon(m, s4, s.nodo);
			Pon(m, s3, s.de);
			if (a == P_HIJO)
			{
				std::memcpy(f + PIEZA, m.ram + s.texto, letras);
				f[PIEZA + letras] = 0;
				Pon(m, s1, s.i);
				Pon(m, s2, 0);
				Pon(m, s5, s.n);
			}
			return a * 4;
		}

		// base: the function's start. con_marco: its frame is on the stack already.
		inline uint32_t Anda(Maquina& m, const Datos& d, Sitio s, uint32_t base, uint32_t inicio, uint32_t ciclos, bool con_marco)
		{
			const CostesCamino& c = s_camino;
			const uint32_t raiz = W(m, U(m, gp) + d.dir[D_RAIZ]);
			const uint8_t* const sep = m.ram + (U(m, gp) + d.dir[D_SEP]);
			const uint8_t* const letras = m.ram + d.dir[D_LETRAS];
			uint32_t una = 0, otra = 0, sencilla = 0; // the last two tables of nodes with their key in themselves, and what it costs to ask for it
			const auto para = [&](uint32_t a, uint32_t n) {
				m.ciclos = ciclos;
				return base + A_medias(m, s, sep, inicio, n, con_marco, a);
			};
			for (;; s.dentro = false)
			{
				const uint32_t antes = ciclos;
				if (!s.dentro)
				{
					ciclos += c.cabeza;
					const bool queda = m.ram[s.texto] != 0;
					if (!queda || !s.nodo)
					{
						if (con_marco)
						{
							const uint8_t* const f = m.ram + U(m, sp);
							m.r[ra][0] = Lee<uint64_t>(f + 112);
							for (int r = 0; r < 7; r++)
								std::memcpy(m.r[s0 + r], f + 16 * r, 16);
							Pon(m, sp, U(m, sp) + MARCO);
						}
						Pon(m, v0, s.nodo);
						m.ciclos = ciclos + c.sale[queda];
						return 1;
					}
				}

				// The piece of text in capital letters, and its hash.
				uint8_t nombre[256];
				uint32_t n = 0, h = 0, minusculas = 0;
				int cual = 0;
				for (const uint8_t* p = m.ram + s.texto; n < 255 && !EsSep(sep, p[n], cual); n++)
				{
					const uint32_t es_minuscula = (letras[static_cast<int8_t>(p[n])] >> 1) & 1;
					const uint8_t l = static_cast<uint8_t>(p[n] - (es_minuscula << 5));
					minusculas += es_minuscula;
					nombre[n] = l;
					h = h * 131 + l;
				}
				nombre[n] = 0;
				h &= 0x7fffffffu;
				if (n == 255 || h == 0 || !Vale(s.nodo, 64))
				{
					ciclos = antes;
					return s.dentro ? 0 : para(P_PIEZA, 0);
				}

				if (!s.dentro)
				{
					const uint8_t* const p = m.ram + s.texto;
					ciclos += c.pieza + (n - 1) * c.copia.no + c.copia.es[cual] + c.copia_fin[cual == 2] + n * c.copiada;
					if (n == 2 && p[0] == '.' && p[1] == '.')
					{
						const uint32_t padre = Padre(m, s.nodo, Mira_nodo(m, s.nodo), s.de, ciclos);
						if (padre == FALLO)
						{
							ciclos = antes;
							return para(P_PIEZA, 0);
						}
						ciclos += c.arriba;
						s.nodo = padre;
						Sigue(m, sep, s.texto, n, cual, ciclos);
						continue;
					}
					ciclos += c.baja;
					// how many children
					const Conocida* k = &Metodo(m, s.nodo, T_CUANTOS);
					uint32_t quien = s.nodo;
					s.i = 0;
					s.n = FALLO;
					if (k->que == CUANTOS_OTRO)
					{
						quien = W(m, quien + 12);
						ciclos += k->coste[quien ? 0 : 1];
						if (!quien)
							s.n = 0;
						else if (Vale(quien, 64))
							k = &Metodo(m, quien, T_CUANTOS);
					}
					if (k->que == CUANTOS_16 || k->que == CUANTOS_24 || k->que == NADA)
					{
						ciclos += k->coste[0];
						s.n = k->que == NADA ? 0 : W(m, quien + (k->que == CUANTOS_16 ? 28 : 36));
					}
					if (s.n > 4096)
					{
						ciclos = antes;
						return para(P_PIEZA, 0);
					}
				}

				uint32_t hallado = 0;
				if (s.i < s.n)
				{
					// where they are
					const Conocida* k = &Metodo(m, s.nodo, T_HIJO);
					uint32_t quien = s.nodo, envuelto = 0;
					if (k->que == HIJO_OTRO)
					{
						quien = W(m, quien + 12);
						envuelto = k->coste[0];
						if (Vale(quien, 64))
							k = &Metodo(m, quien, T_HIJO);
					}
					const uint32_t primero = quien + (k->que == HIJO_24 ? 24 : 16);
					if ((k->que != HIJO_16 && k->que != HIJO_24) || (s.n > 1 && !Vale(W(m, primero + 4), 4 * s.n)))
						return ciclos ? para(P_HIJO, n) : 0;
					const uint8_t* const otros = m.ram + W(m, primero + 4) - 4; // from the second one
					const uint32_t con = c.con + c.clave + (n >> 4) * c.clave_16 + (n & 15) * c.clave_resto + n * c.clave_letra + minusculas * c.minuscula;
					const uint32_t uno = c.hijo + envuelto + k->coste[1], primera = k->coste[0] - k->coste[1], desde = s.i;
					// as many as there is time for before the next event
					const uint32_t hasta = std::min<uint32_t>(s.n, s.i + 1 + static_cast<uint32_t>(std::clamp<int64_t>(m.libres - ciclos, 0, 1 << 24)) / (uno + con));
					uint32_t claves = 0, con_clave = 0;
					bool raro = false;
					for (; s.i < hasta; s.i++)
					{
						const uint32_t hijo = s.i ? Lee<uint32_t>(otros + 4 * s.i) : W(m, primero);
						if (s.i + 6 < hasta)
							_mm_prefetch(reinterpret_cast<const char*>(m.ram + Lee<uint32_t>(otros + 4 * s.i + 24)), _MM_HINT_T0);
						if (!Vale(hijo, 64))
						{
							raro = true;
							break;
						}
						const uint32_t tabla = W(m, hijo);
						uint32_t clave = W(m, hijo + 8), cuesta = sencilla;
						if ((tabla != una && tabla != otra) || !sencilla)
						{
							const Nodo& v = Mira_nodo(m, hijo);
							cuesta = 0;
							if (!Clave(m, hijo, v, clave, cuesta))
							{
								raro = true;
								break;
							}
							if (v.es_clave == CLAVE)
							{
								otra = sencilla ? una : tabla; // the first one goes to both: a table of nobody (0) is not a known one
								una = tabla;
								sencilla = cuesta;
							}
						}
						claves += cuesta;
						con_clave += clave != 0;
						if (clave == h)
						{
							hallado = hijo;
							break;
						}
					}
					const uint32_t vistos = s.i - desde + (hallado != 0);
					ciclos += vistos * uno + claves + con_clave * con + (vistos - con_clave) * c.sin;
					if (desde == 0 && vistos)
						ciclos += primera;
					if (con_clave)
						std::memcpy(m.ram + d.dir[D_NOMBRE], nombre, n + 1);
					if (!hallado && s.i < s.n) // an event is due, or there is a child that the game has to look at
						return raro && ciclos == 0 ? 0 : para(P_HIJO, n);
				}
				ciclos += (hallado ? c.hallado : c.prueba) + c.fuera[s.nodo == raiz];
				if (s.nodo == raiz)
					s.de = s.i;
				s.nodo = hallado;
				Sigue(m, sep, s.texto, n, cual, ciclos);
			}
		}

		inline bool EsCaminoEn(const Codigo& c, uint32_t pc, Datos& d)
		{
			Firma s, crea, sig, pieza, clave, mayus, x;
			if (pc < 0x1000 || !c.es(pc, 154, 0x833e0eb07a53eb49ull, s) || s.n != 21 || s.dir[2] != s.dir[1] + 1 || s.dir[3] != s.dir[1] + 2 || s.dir[7] != s.dir[5] || s.dir[16] != s.dir[8] ||
				s.dir[11] != s.dir[9] || s.dir[20] != s.dir[9] || s.dir[13] != s.dir[10] || s.dir[19] != s.dir[10])
				return false;
			if (!c.es(s.dir[4], 24, 0x4230d32d73633c31ull, crea) || !c.es(s.dir[5], 25, 0xd7d87f27b43078f0ull, x) || !c.es(s.dir[9], 31, 0x379c1dc65d2858dcull, sig) || !c.es(s.dir[15], 69, 0xe008af3cd79fbc94ull, pieza) ||
				!c.es(s.dir[17], 81, 0x48dd5121cfe15ee2ull, x) || !c.es(s.dir[18], 14, 0x7893008229477593ull, clave))
				return false;
			if (!c.es(crea.dir[0], 48, 0x60b55693352a5d43ull, x) || !c.es(crea.dir[1], 69, 0x546367b63414942cull, x) || !c.es(crea.dir[2], 24, 0xecbd00368b92eff0ull, x) || sig.dir[0] != crea.dir[2] || sig.dir[2] != crea.dir[2] ||
				!c.es(sig.dir[1], 24, 0xa06bfac80f92eff0ull, x) || !c.es(pieza.dir[0], 44, 0x4182f5c79ee46fc8ull, x) || clave.dir[0] != crea.dir[1] || clave.dir[3] != clave.dir[1] ||
				!c.es(clave.dir[2], 26, 0xd16ebef9a5268c6aull, mayus) || !c.es(clave.dir[4], 13, 0xfe7a978ea35aca85ull, x))
				return false;
			const auto sitio = [](uint32_t a) { return a >= 0x1000 && a < RAM - 4096; };
			if (!sitio(clave.dir[1]) || (clave.dir[1] & 15) || !sitio(mayus.dir[0]))
				return false;
			d.dir[D_DE] = s.dir[0];
			d.dir[D_SEP] = s.dir[1];
			d.dir[D_PUNTO] = s.dir[6];
			d.dir[D_PUNTOS] = s.dir[8];
			d.dir[D_RAIZ] = s.dir[10];
			d.dir[D_NOMBRE] = clave.dir[1];
			d.dir[D_LETRAS] = mayus.dir[0];
			Olvida(c);

			CostesCamino& k = s_camino;
			const Ve v{c, pc}, nueva{c, s.dir[4]}, igual{c, s.dir[5]}, sigue{c, s.dir[9]}, saca{c, s.dir[15]}, compara{c, s.dir[17]}, hace{c, s.dir[18]};
			const Ve llena{c, crea.dir[0]}, copia{c, crea.dir[1]}, salta{c, crea.dir[2]}, pasa{c, sig.dir[1]}, mueve{c, pieza.dir[0]}, sube{c, clave.dir[2]}, suma{c, clave.dir[4]};
			const uint32_t comun = v(24, 26) + v(27, 30) + v(31, 32) + nueva(0, 12) + nueva(13, 15) + nueva(16, 17) + nueva(18, 23) + llena(0, 2) + llena(3, 5) + llena(32, 36) + llena(37, 45) + 7 * llena(39, 45) +
				llena(46, 47) + copia(0, 4) + 3 * copia(60, 66) + copia(67, 68);
			k.entra[0] = v(0, 12) + v(14, 23) + comun;
			k.entra[1] = v(0, 12) + v(13, 23) + comun;
			k.igual_ini = igual(0, 1) + igual(8, 10);
			k.igual_si = igual(2, 4) + igual(7, 10);
			k.igual_no = igual(2, 4) + igual(5, 6) + igual(23, 24);
			k.igual_fin = igual(11, 13);
			k.igual.pon(igual(19, 21), igual(14, 16), igual(17, 18) + igual(23, 24), igual(22, 24));
			k.punto = v(35, 36) + v(37, 40) + v(41, 42) + v(43, 44);
			k.puntos = v(33, 34) + v(35, 36);
			k.raiz[0] = v(33, 34) + v(46, 48) + v(53, 55);
			k.raiz[1] = v(33, 34) + v(46, 48) + v(49, 51) + v(52, 55);
			k.raiz_sigue = v(56, 57) + v(58, 59);
			k.salta_ini = salta(0, 1) + salta(4, 7);
			k.salta.pon(salta(13, 15), salta(8, 10), salta(11, 12) + salta(17, 18) + salta(19, 21), salta(16, 18));
			k.salta_mas = salta(2, 7);
			k.salta_fin = salta(22, 23);
			k.pasa.pon(pasa(13, 15), pasa(8, 10), pasa(11, 12) + pasa(17, 18) + pasa(22, 23), pasa(16, 18) + pasa(19, 21) + pasa(2, 7));
			k.sigue = sigue(0, 7) + 8 * (sigue(13, 15) + sigue(8, 10)) + sigue(13, 15) + sigue(16, 18) + sigue(23, 24) + pasa(0, 1) + pasa(4, 7) + sigue(25, 26) + sigue(27, 30);
			k.cabeza = v(137, 140);
			k.sale[0] = v(144, 153);
			k.sale[1] = v(141, 142) + v(143, 153);
			const uint32_t otra = saca(49, 50) + saca(29, 33) + saca(34, 35);
			k.copia.pon(saca(41, 43), saca(36, 38), otra + saca(39, 40) + saca(45, 48), otra + saca(44, 48));
			k.copia_fin[0] = saca(49, 50) + saca(51, 54);
			k.copia_fin[1] = saca(52, 54);
			k.pieza = v(141, 142) + v(75, 79) + saca(0, 12) + saca(13, 14) + 8 * (saca(20, 22) + saca(15, 17)) + saca(20, 22) + saca(23, 28) + saca(47, 48) + saca(57, 59) + saca(60, 68) + mueve(0, 3) + mueve(31, 34) +
				mueve(42, 43) + v(80, 82) + v(83, 84) + compara(0, 3) + compara(4, 18) + compara(49, 51) + compara(76, 77) + compara(78, 80);
			k.copiada = mueve(35, 41);
			k.baja = compara(68, 72) + v(93, 95) + v(96, 99);
			k.arriba = 2 * (compara(68, 72) + compara(73, 77)) + v(85, 89) + v(90, 91) + v(135, 136);
			k.prueba = v(127, 129);
			k.hijo = k.prueba + v(101, 104) + v(105, 109) + v(110, 113);
			k.sin = v(122, 123);
			k.con = v(114, 115) + v(116, 118) + v(121, 123);
			k.hallado = v(119, 120) + v(122, 123) + v(124, 125) - v(121, 123);
			k.fuera[0] = v(130, 132) + v(135, 136);
			k.fuera[1] = v(130, 132) + v(133, 136);
			k.clave = hace(0, 5) + hace(6, 8) + hace(9, 10) + hace(11, 13) + copia(0, 4) + copia(5, 19) + copia(20, 30) + copia(59, 66) + copia(67, 68) + sube(0, 5) + sube(6, 15) - sube(10, 15) + sube(24, 25) +
				suma(0, 1) + suma(7, 9) + suma(10, 12);
			k.clave_16 = copia(31, 41);
			k.clave_resto = copia(60, 66);
			k.clave_letra = sube(10, 15) + sube(17, 23) + suma(2, 9);
			k.minuscula = sube(16, 23) - sube(17, 23);
			return true;
		}
	} // namespace arbol

	inline constexpr uint32_t CAMINO_1 = 0x27bdfe30u, CAMINO_2 = 0xffbf0070u, CAMINO_HIJO_1 = 0x0235102au, CAMINO_HIJO_2 = 0x5440ffe4u;
	inline bool EsCamino(const Codigo& c, uint32_t pc, Datos& d) { return arbol::EsCaminoEn(c, pc, d); }
	inline bool EsCaminoHijo(const Codigo& c, uint32_t pc, Datos& d) { return arbol::EsCaminoEn(c, pc - arbol::P_HIJO * 4, d); }

	// The node that a path leads to from another one (or, if it starts with a separator, from the root): 0 if there is none.
	inline uint32_t HazCamino(Maquina& m, const Datos& d)
	{
		using namespace arbol;
		const CostesCamino& c = s_camino;
		const uint32_t g = U(m, gp), pila = U(m, sp), inicio = U(m, a0), desde = U(m, a1);
		if (g - 0x10000 >= RAM - 0x20000 || pila - 0x10000 > RAM - 0x10000 || (pila & 15) || inicio - 0x1000 >= RAM - 0x2000 || (m.r[a1][0] >> 31))
			return 0;
		const uint8_t* const sep = m.ram + (g + d.dir[D_SEP]);
		if (!Conocidos(m, d))
			return 0;
		const uint32_t largo = static_cast<uint32_t>(strnlen(reinterpret_cast<const char*>(m.ram + inicio), 1024));
		if (largo == 1024 || (inicio < d.dir[D_NOMBRE] + 256 && inicio + largo >= d.dir[D_NOMBRE]) || (inicio < pila && inicio + largo >= pila - MARCO))
			return 0;
		uint32_t ciclos = c.entra[desde != 0];
		Sitio s{inicio, desde, desde ? W(m, g + d.dir[D_DE]) : ~0u};
		Salta(m, sep, s.texto, ciclos);
		const uint8_t* const p = m.ram + s.texto;
		int cual;
		const auto empieza = [&](uint32_t n) { // with n dots and nothing else in the piece
			ciclos += c.igual_ini;
			for (uint32_t i = 0; i < n; i++)
			{
				if (p[i] != '.')
				{
					ciclos += c.igual_no;
					return false;
				}
				ciclos += c.igual_si;
			}
			const bool si = EsSep(sep, p[n], cual);
			ciclos += c.igual_fin + (si ? c.igual.es[cual] : c.igual.no);
			return si;
		};
		const bool uno = empieza(1), dos = empieza(2);
		if (dos)
			ciclos += c.puntos;
		else
		{
			if (uno)
				ciclos += c.punto;
			else
			{
				if (m.ram[inicio] != '/' && m.ram[inicio] != 0x5c) // by its name alone: another search
					return 0;
				s.nodo = W(m, g + d.dir[D_RAIZ]);
				ciclos += c.raiz[m.ram[inicio] == '/'] + (*p ? c.raiz_sigue : 0);
			}
			if (*p) // the root's own name isn't looked at
			{
				const uint32_t n = Letras(m, sep, s.texto, cual);
				Sigue(m, sep, s.texto, n, cual, ciclos);
			}
		}
		return Anda(m, d, s, d.pc, inicio, ciclos, false);
	}

	// The same, from the test before one of the children: where an event stopped it, or where the game's code is. Its row in the table goes with the other's: both or none.
	inline uint32_t HazCaminoHijo(Maquina& m, const Datos& d)
	{
		using namespace arbol;
		const uint32_t g = U(m, gp), pila = U(m, sp);
		if (g - 0x10000 >= RAM - 0x20000 || pila - 0x10000 > RAM - 0x10000 - MARCO || (pila & 15))
			return 0;
		const uint8_t* const f = m.ram + pila;
		const uint8_t* const sep = m.ram + (g + d.dir[D_SEP]);
		Sitio s{Lee<uint32_t>(f + TEXTO), U(m, s4), U(m, s3), U(m, s1), U(m, s5), true};
		if (!Conocidos(m, d) || Lee<uint64_t>(f + TEXTO + 4) != static_cast<uint64_t>(sep[0] | sep[1] << 8) || s.texto - 0x1000 >= RAM - 0x2000 || s.i > s.n || s.n > 4096 || U(m, s2) != 0)
			return 0;
		const uint32_t largo = static_cast<uint32_t>(strnlen(reinterpret_cast<const char*>(m.ram + s.texto), 1024));
		if (largo == 1024 || (s.texto < d.dir[D_NOMBRE] + 256 && s.texto + largo >= d.dir[D_NOMBRE]))
			return 0;
		int cual;
		const uint32_t n = Letras(m, sep, s.texto, cual);
		if (n >= 255 || f[PIEZA + n] || std::memcmp(f + PIEZA, m.ram + s.texto, n) != 0)
			return 0;
		return Anda(m, d, s, d.pc - P_HIJO * 4, 0, 0, true);
	}

	namespace arbol
	{
		// ---- Busca ----
		struct alignas(64) CostesBusca
		{
			uint32_t vacio, entra, si, compara, padres_si, padres_no, sin_lista, lista; // a tracker
			uint32_t sube_uno, sube_si, sube_fin; // the nodes over it
			uint32_t uno_no, uno_si, uno_vuelve; // each one of its list
		};
		inline CostesBusca s_busca;
		enum DirBusca { B_HAY, B_TIPO };
		enum Dice { NO, SI, NO_SE };

		struct Pregunta
		{
			const uint32_t clave;
			const uint32_t hay; // the class of the ones to go into: whether it has its number
			const int16_t tipo; // and the number
			const bool padres; // the nodes over them too
			uint32_t ciclos = 0, vistos = 0;
			uint32_t una = 1, dos = 1, c_clave = 0, c_padre = 0; // the last two tables of nodes with their key and their parent in themselves, and the cycles of asking them
			uint32_t otra[2] = {}, c_otra[2] = {}; // the last two functions that said that theirs is another class, and their cycles: nothing changes during a call
		};

		// Is an object of that class? "f": the function in its table that says it. Its own number is compared first, then the ones of the classes over it.
		inline Dice EsDe(const Maquina& m, Pregunta& q, uint32_t f, uint32_t& ciclos)
		{
			const Conocida& k = Mira(f);
			if (k.que != ES_UN)
				return NO_SE;
			const uint8_t* const g = m.ram + U(m, gp);
			for (int j = 0; j < k.niveles; j++)
			{
				if (g[k.hay[j]] == 0) // it takes its number now: the game's
					return NO_SE;
				if (Lee<int16_t>(g + k.cual[j]) == q.tipo)
				{
					ciclos += k.coste[j] + (j + 1 < k.niveles ? k.coste[6] : 0);
					return SI;
				}
			}
			q.otra[1] = q.otra[0];
			q.c_otra[1] = q.c_otra[0];
			q.otra[0] = f;
			q.c_otra[0] = k.coste[k.niveles - 1];
			ciclos += q.c_otra[0];
			return NO;
		}

		// Has one of the nodes from this one up the key? ("de": as Padre's.) Meanwhile the list that comes next is brought near ("lista": one of it a step).
		inline Dice Sube(const Maquina& m, Pregunta& q, uint32_t nodo, uint32_t de, uint32_t lista, uint32_t& ciclos)
		{
			const CostesBusca& c = s_busca;
			uint32_t vistos = 0, suma = 0;
			for (; nodo; vistos++)
			{
				if (Vale(lista, 200))
				{
					_mm_prefetch(reinterpret_cast<const char*>(m.ram + W(m, lista - 4) + T_ES_UN), _MM_HINT_T0);
					lista = W(m, lista);
				}
				if (!Vale(nodo, 64) || vistos > 200)
					return NO_SE;
				if (const uint32_t tabla = W(m, nodo); tabla == q.una || tabla == q.dos)
				{
					suma += q.c_clave;
					if (W(m, nodo + 8) == q.clave)
						break;
					suma += q.c_padre;
					nodo = W(m, nodo + 4);
					continue;
				}
				const Nodo& v = Mira_nodo(m, nodo);
				uint32_t clave;
				if (!Clave(m, nodo, v, clave, ciclos))
					return NO_SE;
				if (clave == q.clave)
					break;
				if (v.es_clave == CLAVE && v.es_padre == PADRE)
				{
					q.dos = v.c_clave == q.c_clave && v.c_padre == q.c_padre ? q.una : 1;
					q.una = v.tabla;
					q.c_clave = v.c_clave;
					q.c_padre = v.c_padre;
				}
				nodo = Padre(m, nodo, v, de, ciclos);
				if (nodo == FALLO)
					return NO_SE;
			}
			ciclos += suma;
			ciclos += vistos * c.sube_uno + (nodo ? c.sube_si : c.sube_fin);
			return nodo ? SI : NO;
		}

		// quien: a tracker, on a node or on none.
		inline Dice BuscaEn(const Maquina& m, Pregunta& q, uint32_t quien, bool con_lista, int nivel)
		{
			const CostesBusca& c = s_busca;
			if (!Vale(quien, 64) || nivel > 16)
				return NO_SE;
			const uint32_t nodo = W(m, quien + 16);
			if (!nodo)
			{
				q.ciclos += c.vacio;
				return NO;
			}
			uint32_t clave, ciclos = c.entra;
			if (!Vale(nodo, 64))
				return NO_SE;
			const Nodo& v = Mira_nodo(m, nodo);
			if (!Clave(m, nodo, v, clave, ciclos))
				return NO_SE;
			if (clave == q.clave)
			{
				q.ciclos += ciclos + c.si;
				return SI;
			}
			ciclos += c.compara;
			if (q.padres)
			{
				const uint32_t rama = W(m, quien + 24);
				if (!Vale(rama, 72))
					return NO_SE;
				const uint32_t donde = rama + 72 + 4 * W(m, rama + 68);
				if (!Vale(donde, 4))
					return NO_SE;
				const uint32_t de = W(m, donde); // the branch that the tracker is on
				const uint32_t padre = Padre(m, nodo, v, de, ciclos);
				const Dice r = padre == FALLO ? NO_SE : Sube(m, q, padre, de, con_lista ? W(m, quien + 44) : 0, ciclos);
				if (r != NO)
				{
					q.ciclos += ciclos + c.padres_si;
					return r;
				}
				ciclos += c.padres_no;
			}
			if (!con_lista)
			{
				q.ciclos += ciclos + c.sin_lista;
				return NO;
			}
			ciclos += c.lista;
			uint32_t esl = W(m, quien + 44);
			if (esl && m.ram[q.hay] == 0)
				return NO_SE;
			for (; esl; esl = W(m, esl))
			{
				const uint32_t uno = esl - 4;
				if (!Vale(uno, 200) || ++q.vistos > 200)
					return NO_SE;
				const uint32_t tabla = W(m, uno);
				if (!Vale(tabla, 112))
					return NO_SE;
				const uint32_t f = W(m, tabla + T_ES_UN);
				const int antes = f == q.otra[0] ? 0 : f == q.otra[1] ? 1 : 2;
				if (antes < 2 && f)
				{
					ciclos += q.c_otra[antes] + c.uno_no;
					continue;
				}
				const Dice es = EsDe(m, q, f, ciclos);
				if (es == NO)
				{
					ciclos += c.uno_no;
					continue;
				}
				const Dice r = es == SI ? BuscaEn(m, q, uno + 132, true, nivel + 1) : NO_SE;
				if (r != NO)
				{
					q.ciclos += ciclos + c.uno_si;
					return r;
				}
				ciclos += c.uno_vuelve;
			}
			q.ciclos += ciclos;
			return NO;
		}
	} // namespace arbol

	inline constexpr uint32_t LLAVE_1 = 0x27bdffb0u, LLAVE_2 = 0xffbf0040u;

	inline bool EsLlave(const Codigo& c, uint32_t pc, Datos& d)
	{
		using namespace arbol;
		Firma s, x;
		if (!c.es(pc, 88, 0x5a1321dec0c6dcf4ull, s) || s.n != 7 || s.dir[3] != s.dir[1] || s.dir[5] != s.dir[2] || s.dir[6] != s.dir[4] || !c.es(s.dir[0], 36, 0x31bc5e50da731562ull, x))
			return false;
		d.dir[B_HAY] = s.dir[1];
		d.dir[B_TIPO] = s.dir[4];
		Olvida(c);
		CostesBusca& k = s_busca;
		const Ve v{c, pc}, w{c, s.dir[0]};
		const uint32_t sale = v(81, 87), otra = w(26, 28), uno = v(40, 41) + v(42, 45) + v(46, 48) + v(56, 59) + v(60, 62), baja = uno + v(63, 64) + v(65, 67) + v(68, 71);
		k.vacio = v(0, 11) + v(80, 87);
		k.entra = v(0, 11) + v(12, 15) + v(16, 19);
		k.si = v(20, 21) + sale;
		k.compara = v(22, 23);
		k.padres_no = v(24, 31) + w(0, 10) + w(11, 12) + w(27, 28) + v(32, 33);
		k.padres_si = k.padres_no + v(34, 35) + sale;
		k.sin_lista = v(36, 37) + sale;
		k.lista = v(36, 37) + v(38, 39) + v(78, 79) + v(80, 87); // and its end
		k.sube_uno = w(13, 15) + w(16, 19) + w(22, 25) + otra;
		k.sube_si = w(13, 15) + w(16, 19) + w(20, 21) + w(30, 35);
		k.sube_fin = w(29, 35);
		k.uno_no = uno + v(63, 64) + v(78, 79);
		k.uno_si = baja + v(72, 74) + v(75, 76) + sale - v(80, 87);
		k.uno_vuelve = baja + v(72, 74) + v(77, 79);
		return true;
	}

	// 1 if the tracker (a0) is on a node with the key at a1; if a2, or under one; if a3, or if one of those in its list is. It writes nothing.
	inline uint32_t HazLlave(Maquina& m, const Datos& d)
	{
		using namespace arbol;
		const uint32_t g = U(m, gp);
		if (g - 0x10000 >= RAM - 0x20000 || !Vale(U(m, a1), 4))
			return 0;
		Pregunta q{W(m, U(m, a1)), g + d.dir[B_HAY], Lee<int16_t>(m.ram + (g + d.dir[B_TIPO])), m.r[a2][0] != 0};
		const Dice r = BuscaEn(m, q, U(m, a0), m.r[a3][0] != 0, 0);
		if (r == NO_SE)
			return 0;
		Pon(m, v0, r == SI);
		m.ciclos = q.ciclos;
		return 1;
	}
} // namespace ForjaMano
