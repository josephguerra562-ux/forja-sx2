// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2: the script machine (Lua 5.0's, its public source: lvm.c, ldo.c and ltable.c, with floats for numbers).
// The game's scripts run on it: a loop that takes one instruction after another, with the calls between the script's functions, the reads and
// writes of its tables (with the tables that they inherit from) and the calls to the game's own functions. Here the whole loop goes on by
// itself, the "for" loops over a table with their two usual iterators too: the usual side of each instruction is done, and the rest
// (functions as metamethods, new keys, errors, strings made, closures, a stack that must grow, hooks) goes to the game's code of that
// instruction, that comes back to the loop. There are three ways in: the function's start, the loop's own start and the place where one of
// the game's functions that the script called comes back.
#pragma once

#include <algorithm>
#include <initializer_list>

#include "ForjaMano.h"
#include "ForjaManoChoque.h" // SumaFpu

namespace ForjaMano
{
	namespace guion
	{
		// Datos::dir. The first three are places of the code, in the PS2.
		enum Direccion { MAQUINA, LAZO, LLAMA_C, VUELVE_VM, ITERA, SIGUIENTE };
		// lua_State, CallInfo, and what else is looked at: where each thing is.
		enum : uint32_t { TOP = 8, BASE = 12, GLOBAL = 16, CI = 20, ULTIMO = 24, FIN_CI = 36, CUANTAS_C = 46, GANCHOS = 48, ABIERTAS = 72 };
		enum : uint32_t { CI_BASE = 0, CI_TOP = 4, CI_ESTADO = 8, CI_PC = 12, CI_DONDE = 16, CI_COLAS = 20, CI_MIDE = 24 };
		enum : uint32_t { NADA = 0, LOGICO = 1, NUMERO = 3, TEXTO = 4, TABLA = 5, FUNCION = 6 };
		enum : uint32_t { MARCO = 176, MARCO_PC = 172, MARCO_LLAMA = 80, NOMBRES = 84, INDICE = 0, NUEVO_INDICE = 1 };
		constexpr uint32_t TOPE = 0x2000000 - 0x2100; // a good address: RAM's plain window, with room after it for what is read from there

		enum Coste
		{
			C_LAZO, C_ENTRA,
			C_MUEVE, C_CONSTANTE, C_LOGICO, C_LOGICO_SALTA, C_NADAS, C_NADAS_OTRA, C_DE_FUERA, C_A_FUERA,
			C_GLOBAL, C_GLOBAL_NADA, C_LEE, C_LEE_NADA, C_PON_GLOBAL, C_PON,
			C_YO, C_YO_NADA,
			C_CUENTA, C_POR, C_MENOS, C_NO, C_SALTA, C_IGUAL_OTRO, C_IGUAL_MISMO, C_IGUAL_SI, C_IGUAL_NO, C_MENOR, C_MENOR_SI, C_MENOR_NO, C_PRUEBA_SI, C_PRUEBA_NO, C_PRUEBA_NADA, C_PRUEBA_LOGICO, C_PRUEBA_ALGO,
			C_PASO, C_PASO_FIN, C_LISTA, C_LISTA_OTRA, C_PREPARA,
			C_TEXTO_1, C_TEXTO_OTRO, C_TEXTO_AJENO, C_TEXTO_NO,
			C_CLAVE_TEXTO, C_CLAVE_N, C_EN_LISTA, C_EN_NODOS, C_NUMERO_OTRO, C_NUMERO_DISTINTO, C_NUMERO_NO,
			C_GUARDA, C_GUARDA_NADA, C_SIN_META, C_SIN_META_PON, C_META, C_META_PON, C_SUBE, C_SUBE_NADA,
			C_LLAMA, C_LLAMA_NADA, C_LLAMA_C, C_VUELVE_C,
			C_DEVUELVE, C_DEVUELVE_MULTI, C_RESULTADO, C_RESULTADO_NADA, C_REGRESA, C_REGRESA_CIERRA, C_REGRESA_FIN,
			C_VUELTA, C_VUELTA_SALTA, C_VUELTA_FIN, C_VUELTA_COPIA, C_ITERA, C_ITERA_CERO, C_ITERA_NADA, C_SIGUIENTE, C_SIGUIENTE_BUSCA, C_SIGUIENTE_NODO, C_SIGUIENTE_LISTA, C_SIGUIENTE_PASO, C_SIGUIENTE_PASO_N, C_SIGUIENTE_NADA,
			N_COSTES
		};
		inline uint32_t s_coste[N_COSTES]; // the same code, the same costs: one copy is enough
		inline constexpr uint8_t NO_ESTA[8] = {}; // the machine's own nil: what a table gives for a key it doesn't have

		static inline uint32_t L32(const uint8_t* p) { return Lee<uint32_t>(p); }
		static inline void P32(uint8_t* p, uint32_t v) { Deja<uint32_t>(p, v); }
		static inline void Copia(uint8_t* a, const uint8_t* de) { Deja<uint64_t>(a, Lee<uint64_t>(de)); }
		static inline uint64_t Valor(uint32_t tipo, uint32_t v) { return (static_cast<uint64_t>(v) << 32) | tipo; }
		static inline bool Finito(uint32_t v) { return (v & 0x7f800000u) != 0x7f800000u; }
		static inline __m128 F(uint32_t v) { return _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(v))); }
		static inline uint32_t B(__m128 v) { return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(v))); }

		// A key that is a text, in its table. NO_ESTA: it isn't there; null: something odd.
		static inline const uint8_t* PorTexto(const uint8_t* ram, uint32_t tabla, uint32_t texto, uint32_t& ciclos)
		{
			if (tabla >= TOPE || texto >= TOPE)
				return nullptr;
			const uint8_t* const t = ram + tabla;
			const uint64_t busca = Valor(TEXTO, texto);
			uint32_t n = L32(t + 16) + (L32(ram + texto + 8) & ((1u << (t[7] & 31)) - 1)) * 20;
			ciclos += s_coste[C_TEXTO_1];
			for (int k = 0; k < 4096; k++)
			{
				if (n >= TOPE)
					return nullptr;
				const uint8_t* const p = ram + n;
				if (Lee<uint64_t>(p) == busca)
					return p + 8;
				ciclos += s_coste[L32(p) == TEXTO ? C_TEXTO_OTRO : C_TEXTO_AJENO];
				n = L32(p + 16);
				if (n == 0)
				{
					ciclos += s_coste[C_TEXTO_NO];
					return NO_ESTA;
				}
			}
			return nullptr;
		}

		// A whole number's place: in the list, or among the nodes.
		static inline const uint8_t* PorEntero(const uint8_t* ram, uint32_t tabla, int32_t entero, uint32_t& ciclos)
		{
			if (tabla >= TOPE)
				return nullptr;
			const uint8_t* const t = ram + tabla;
			if (entero > 0 && entero <= Lee<int32_t>(t + 28))
			{
				ciclos += s_coste[C_EN_LISTA];
				const uint32_t a = L32(t + 12) + (static_cast<uint32_t>(entero) - 1) * 8;
				return a < TOPE ? ram + a : nullptr;
			}
			ciclos += s_coste[C_EN_NODOS];
			const __m128 f = _mm_cvtsi32_ss(_mm_setzero_ps(), entero);
			uint32_t n = L32(t + 16) + (B(SumaFpu(f, _mm_set_ss(1.0f))) % (((1u << (t[7] & 31)) - 1) | 1)) * 20;
			for (int k = 0; k < 4096; k++)
			{
				if (n >= TOPE)
					return nullptr;
				const uint8_t* const p = ram + n;
				const bool numero = L32(p) == NUMERO;
				if (numero && _mm_ucomieq_ss(F(L32(p + 4)), f))
					return p + 8;
				n = L32(p + 16);
				ciclos += s_coste[numero ? C_NUMERO_DISTINTO : C_NUMERO_OTRO];
				if (n == 0)
				{
					ciclos += s_coste[C_NUMERO_NO];
					return NO_ESTA;
				}
			}
			return nullptr;
		}

		// A float that is a whole number, as that; INT32_MIN: it isn't.
		static inline int32_t Entero(uint32_t v)
		{
			const int32_t entero = _mm_cvttss_si32(F(v));
			return _mm_ucomieq_ss(_mm_cvtsi32_ss(_mm_setzero_ps(), entero), F(v)) ? entero : INT32_MIN;
		}

		// A key of any of the usual kinds: a text or a whole number.
		static inline const uint8_t* PorClave(const uint8_t* ram, uint32_t tabla, const uint8_t* clave, uint32_t& ciclos)
		{
			const uint32_t tipo = L32(clave), v = L32(clave + 4);
			if (tipo == TEXTO)
			{
				ciclos += s_coste[C_CLAVE_TEXTO];
				return PorTexto(ram, tabla, v, ciclos);
			}
			const int32_t entero = tipo == NUMERO ? Entero(v) : INT32_MIN;
			ciclos += s_coste[C_CLAVE_N];
			return entero == INT32_MIN ? nullptr : PorEntero(ram, tabla, entero, ciclos);
		}

		// That metamethod of a table. NO_ESTA: it has none; null: something odd. marca: where to note that it has none, if it wasn't noted.
		static inline const uint8_t* Meta(const uint8_t* ram, const uint8_t* l, uint32_t tabla, uint32_t cual, uint8_t*& marca, uint32_t& ciclos)
		{
			const uint32_t meta = L32(ram + tabla + 8);
			marca = nullptr;
			if (meta >= TOPE)
				return nullptr;
			if (ram[meta + 6] & (1u << cual))
			{
				ciclos += s_coste[C_SIN_META + cual];
				return NO_ESTA;
			}
			const uint32_t g = L32(l + GLOBAL);
			if (g >= TOPE)
				return nullptr;
			ciclos += s_coste[C_META + cual];
			const uint8_t* const v = PorTexto(ram, meta, L32(ram + g + NOMBRES + 4 * cual), ciclos);
			if (v && L32(v) == NADA)
			{
				marca = const_cast<uint8_t*>(ram) + meta + 6;
				return NO_ESTA;
			}
			return v;
		}

		// The key wasn't in the table: in the one that it takes the rest from, and so on. Null: something odd, or a function has to say it.
		static inline const uint8_t* Hereda(const uint8_t* ram, const uint8_t* l, uint32_t tabla, const uint8_t* clave, uint8_t*& marca, uint32_t& ciclos)
		{
			for (int k = 0; k < 16; k++)
			{
				const uint8_t* const de = Meta(ram, l, tabla, INDICE, marca, ciclos);
				if (!de || L32(de) == NADA)
					return de;
				if (L32(de) != TABLA)
					return nullptr;
				tabla = L32(de + 4);
				ciclos += s_coste[C_SUBE];
				const uint8_t* const v = PorClave(ram, tabla, clave, ciclos);
				if (!v || L32(v) != NADA)
					return v;
				ciclos += s_coste[C_SUBE_NADA];
			}
			return nullptr;
		}

		// The code of each instruction in the game's, from the function's start.
		inline constexpr uint16_t SITIOS[35] = {0x154, 0x178, 0x1a0, 0x1d4, 0x208, 0x234, 0x2a0, 0x370, 0x39c, 0x3c8, 0x434, 0x48c, 0x584, 0x628, 0x6cc, 0x770, 0x81c, 0x88c, 0x914, 0x96c, 0x9d4, 0xa00, 0xb00, 0xba8, 0xc50, 0xcf8, 0xcf8, 0xe60, 0xf08, 0x1010, 0x10f8, 0x1178, 0x1178, 0x1224, 0x1238};

		struct Estado
		{
			uint8_t* l; // lua_State
			uint8_t* marco; // the machine's frame on the PS2's stack
			uint32_t sp, k, cl, pc; // its stack pointer, the function's constants, the function, the next instruction
			uint32_t ciclos; // 0: nothing is done yet
		};

		// A function of the script that goes on: from its variables and its next instruction. False: something odd.
		struct Funcion_
		{
			uint32_t base, pc, cl, k;
			bool mira(const uint8_t* ram, uint32_t donde, uint32_t sigue)
			{
				base = donde;
				pc = sigue;
				if (base - 8 >= TOPE - 8 || pc - 4 >= TOPE - 4)
					return false;
				cl = L32(ram + base - 4);
				if (cl >= TOPE)
					return false;
				const uint32_t p = L32(ram + cl + 12);
				if (p >= TOPE)
					return false;
				k = L32(ram + p + 8);
				return k < TOPE;
			}
		};

		// After a function: its results to where the caller wants them, and its CallInfo off.
		static inline void Recoge(uint8_t* ram, uint8_t* l, uint32_t ci, int32_t quiere, uint32_t primero, uint32_t& ciclos)
		{
			const uint32_t top = L32(l + TOP);
			uint32_t a = L32(ram + ci + CI_BASE) - 8;
			P32(l + CI, ci - CI_MIDE);
			P32(l + BASE, L32(ram + ci - CI_MIDE + CI_BASE));
			ciclos += s_coste[C_DEVUELVE];
			int32_t faltan = quiere;
			for (; faltan != 0 && primero < top; faltan--, primero += 8, a += 8)
			{
				Copia(ram + a, ram + primero);
				ciclos += s_coste[C_RESULTADO];
			}
			for (; faltan > 0; faltan--, a += 8)
			{
				P32(ram + a, NADA);
				ciclos += s_coste[C_RESULTADO_NADA];
			}
			P32(l + TOP, a);
			if (quiere >= 0)
			{
				ciclos += s_coste[C_DEVUELVE_MULTI];
				P32(l + TOP, L32(ram + ci - CI_MIDE + CI_TOP));
			}
		}

		// The machine: it goes on until an event is due, the game has to do something, or it's over (1).
		static uint32_t Anda(Maquina& m, const Datos& d, Estado e)
		{
			uint8_t* const ram = m.ram;
			uint8_t* const l = e.l;
			const uint32_t* const coste = s_coste;
			const uint32_t tope = static_cast<uint32_t>(std::clamp<int64_t>(m.libres, 1, 0x40000000)); // (one instruction at least)
			uint32_t ciclos = e.ciclos, pc = e.pc, k = e.k, cl = e.cl;
			uint8_t* base = ram + L32(l + BASE);
			const auto sale_al_lazo = [&]() -> uint32_t {
				if (ciclos == 0)
					return 0;
				P32(e.marco + MARCO_PC, pc);
				Pon(m, s1, k);
				Pon(m, s4, static_cast<uint32_t>(l - ram));
				Pon(m, s5, cl);
				Pon(m, sp, e.sp);
				m.ciclos = ciclos;
				return d.dir[LAZO];
			};
			if (L32(l + BASE) >= TOPE || cl >= TOPE || k >= TOPE || pc >= TOPE || l[GANCHOS] != 0)
				return sale_al_lazo();
			for (;;)
			{
				if (ciclos >= tope)
					return sale_al_lazo();
				const uint32_t i = L32(ram + pc), op = i & 63, antes = ciclos;
				uint8_t* const ra = base + (i >> 24) * 8;
				if (op >= 35)
					return sale_al_lazo();
				pc += 4;
				const auto registro = [&](uint32_t cual) { return base + cual * 8; };
				const auto rk = [&](uint32_t cual) { return cual < 250 ? base + cual * 8 : ram + k + (cual - 250) * 8; };
				const auto uno = [&] { return (i >> 15) & 511; };
				const auto dos = [&] { return (i >> 6) & 511; };
				const auto largo = [&] { return (i >> 6) & 0x3ffff; };
				const auto va = [&](uint32_t salto) {
					const uint32_t luego = pc + salto * 4 - 131071u * 4;
					if (luego >= TOPE)
						return false;
					pc = luego;
					return true;
				};
				switch (op)
				{
					case 0: // MOVE
						Copia(ra, registro(uno()));
						ciclos += coste[C_MUEVE];
						continue;
					case 1: // LOADK
					{
						const uint32_t a = k + largo() * 8;
						if (a >= TOPE)
							break;
						Copia(ra, ram + a);
						ciclos += coste[C_CONSTANTE];
						continue;
					}
					case 2: // LOADBOOL
						Deja<uint64_t>(ra, Valor(LOGICO, uno()));
						if (dos())
						{
							pc += 4;
							ciclos += coste[C_LOGICO_SALTA];
						}
						else
							ciclos += coste[C_LOGICO];
						continue;
					case 3: // LOADNIL
					{
						uint8_t* a = registro(uno());
						ciclos += coste[C_NADAS];
						for (P32(a, NADA); a > ra; P32(a, NADA))
						{
							a -= 8;
							ciclos += coste[C_NADAS_OTRA];
						}
						continue;
					}
					case 4: // GETUPVAL
					case 8: // SETUPVAL
					{
						const uint32_t caja = L32(ram + cl + 24 + uno() * 4);
						if (caja >= TOPE)
							break;
						const uint32_t a = L32(ram + caja + 8);
						if (a >= TOPE)
							break;
						if (op == 4)
							Copia(ra, ram + a);
						else
							Copia(ram + a, ra);
						ciclos += coste[op == 4 ? C_DE_FUERA : C_A_FUERA];
						continue;
					}
					case 5: // GETGLOBAL
					{
						const uint32_t a = k + largo() * 8, t = L32(ram + cl + 20);
						if (a >= TOPE)
							break;
						const uint8_t* v = PorTexto(ram, t, L32(ram + a + 4), ciclos);
						if (!v)
							break;
						if (L32(v) != NADA)
							ciclos += coste[C_GLOBAL];
						else
						{
							uint8_t* marca;
							if (L32(ram + a) != TEXTO || !(v = Hereda(ram, l, t, ram + a, marca, ciclos)))
								break;
							if (marca)
								*marca |= 1u << INDICE;
							ciclos += coste[C_GLOBAL_NADA];
						}
						Copia(ra, v);
						continue;
					}
					case 6: // GETTABLE
					{
						const uint8_t* const t = registro(uno());
						if (L32(t) != TABLA)
							break;
						const uint8_t* const clave = rk(dos());
						const uint8_t* v = PorClave(ram, L32(t + 4), clave, ciclos);
						if (!v)
							break;
						if (L32(v) != NADA)
							ciclos += coste[C_LEE];
						else
						{
							uint8_t* marca;
							if (!(v = Hereda(ram, l, L32(t + 4), clave, marca, ciclos)))
								break;
							if (marca)
								*marca |= 1u << INDICE;
							ciclos += coste[C_LEE_NADA];
						}
						Copia(ra, v);
						continue;
					}
					case 7: // SETGLOBAL
					case 9: // SETTABLE
					{
						const uint32_t a = op == 7 ? k + largo() * 8 : 0;
						if (a >= TOPE || (op == 9 && L32(ra) != TABLA))
							break;
						const uint32_t t = op == 7 ? L32(ram + cl + 20) : L32(ra + 4);
						const uint8_t* const clave = op == 7 ? ram + a : rk(uno());
						const uint8_t* const v = PorClave(ram, t, clave, ciclos);
						if (!v || v == NO_ESTA) // a new key: the table may have to grow
							break;
						uint8_t* marca = nullptr;
						if (L32(v) == NADA)
						{
							const uint8_t* const otra = L32(ram + t + 8) == t ? nullptr : Meta(ram, l, t, NUEVO_INDICE, marca, ciclos);
							if (!otra || L32(otra) != NADA)
								break;
							ciclos += coste[C_GUARDA_NADA];
						}
						else
							ciclos += coste[C_GUARDA];
						ram[t + 6] = 0;
						if (marca)
							*marca |= 1u << NUEVO_INDICE;
						Copia(const_cast<uint8_t*>(v), op == 7 ? ra : rk(dos()));
						ciclos += coste[op == 7 ? C_PON_GLOBAL : C_PON];
						continue;
					}
					case 11: // SELF
					{
						const uint8_t* const t = registro(uno());
						const uint8_t* const clave = rk(dos());
						const uint32_t tabla = L32(t + 4);
						if (L32(clave) != TEXTO || L32(t) != TABLA || clave == ra + 8) // the last one: the game looks at the key after putting the object there
							break;
						const uint8_t* v = PorTexto(ram, tabla, L32(clave + 4), ciclos);
						if (!v)
							break;
						if (L32(v) != NADA)
							ciclos += coste[C_YO];
						else
						{
							uint8_t* marca;
							if (!(v = Hereda(ram, l, tabla, clave, marca, ciclos)))
								break;
							if (marca)
								*marca |= 1u << INDICE;
							ciclos += coste[C_YO_NADA];
						}
						const uint64_t valor = Lee<uint64_t>(v), objeto = Lee<uint64_t>(t);
						Deja<uint64_t>(ra + 8, objeto);
						Deja<uint64_t>(ra, valor);
						continue;
					}
					case 12: // ADD
					case 13: // SUB
					case 14: // MUL
					{
						const uint8_t *const x = rk(uno()), *const y = rk(dos());
						if (L32(x) != NUMERO || L32(y) != NUMERO)
							break;
						const uint32_t a = L32(x + 4), b = L32(y + 4);
						const uint32_t r = B(op == 14 ? _mm_mul_ss(F(a), F(b)) : SumaFpu(F(a), F(b), op == 13));
						if (!Finito(a) || !Finito(b) || !Finito(r))
							break;
						Deja<uint64_t>(ra, Valor(NUMERO, r));
						ciclos += coste[op == 14 ? C_POR : C_CUENTA];
						continue;
					}
					case 17: // UNM
					{
						const uint8_t* const x = registro(uno());
						const uint32_t a = L32(x + 4);
						if (L32(x) != NUMERO || !Finito(a))
							break;
						Deja<uint64_t>(ra, Valor(NUMERO, a ^ 0x80000000u));
						ciclos += coste[C_MENOS];
						continue;
					}
					case 18: // NOT
					{
						const uint8_t* const x = registro(uno());
						const uint32_t tipo = L32(x), no = tipo == NADA || (tipo == LOGICO && L32(x + 4) == 0);
						Deja<uint64_t>(ra, Valor(LOGICO, no));
						ciclos += coste[C_NO] + coste[C_PRUEBA_NADA + std::min<uint32_t>(tipo, 2)];
						continue;
					}
					case 20: // JMP
						ciclos += coste[C_SALTA];
						if (!va(largo()))
							break;
						continue;
					case 21: // EQ
					{
						const uint8_t *const x = rk(uno()), *const y = rk(dos());
						const uint32_t tipo = L32(x), a = L32(x + 4), b = L32(y + 4);
						bool si = false;
						if (tipo != L32(y))
							ciclos += coste[C_IGUAL_OTRO];
						else
						{
							if (tipo == NUMERO)
							{
								if (!Finito(a) || !Finito(b))
									break;
								si = _mm_ucomieq_ss(F(a), F(b));
							}
							else if ((tipo == TABLA || tipo == 7) && a != b)
								break; // it may have its own way to compare
							else
								si = tipo == NADA || a == b;
							ciclos += coste[C_IGUAL_MISMO];
						}
						if (si == (i >> 24 != 0) && (i >> 24) < 2)
						{
							ciclos += coste[C_IGUAL_SI];
							if (!va(((L32(ram + pc) >> 6) & 0x3ffff) + 1))
								break;
						}
						else
						{
							ciclos += coste[C_IGUAL_NO];
							pc += 4;
						}
						continue;
					}
					case 22: // LT
					case 23: // LE
					{
						const uint8_t *const x = rk(uno()), *const y = rk(dos());
						const uint32_t a = L32(x + 4), b = L32(y + 4);
						if (L32(x) != NUMERO || L32(y) != NUMERO || !Finito(a) || !Finito(b))
							break;
						ciclos += coste[C_MENOR];
						const bool si = op == 22 ? _mm_ucomilt_ss(F(a), F(b)) : _mm_ucomile_ss(F(a), F(b));
						if (si == (i >> 24 != 0) && (i >> 24) < 2)
						{
							ciclos += coste[C_MENOR_SI];
							if (!va(((L32(ram + pc) >> 6) & 0x3ffff) + 1))
								break;
						}
						else
						{
							ciclos += coste[C_MENOR_NO];
							pc += 4;
						}
						continue;
					}
					case 24: // TEST
					{
						const uint8_t* const x = registro(uno());
						const uint32_t tipo = L32(x), no = tipo == NADA || (tipo == LOGICO && L32(x + 4) == 0);
						ciclos += coste[C_PRUEBA_NADA + std::min<uint32_t>(tipo, 2)];
						if (dos() == no)
						{
							ciclos += coste[C_PRUEBA_NO];
							pc += 4;
							continue;
						}
						const uint32_t salto = (L32(ram + pc) >> 6) & 0x3ffff, luego = pc + salto * 4 - 131070u * 4;
						if (luego >= TOPE)
							break;
						Copia(ra, x);
						pc = luego;
						ciclos += coste[C_PRUEBA_SI];
						continue;
					}
					case 25: // CALL
					{
						const uint32_t b = uno(), aqui = static_cast<uint32_t>(ra - ram), top = b ? aqui + b * 8 : L32(l + TOP);
						const uint32_t ci = L32(l + CI), f = L32(ra + 4), queda = L32(l + ULTIMO) - top;
						if (L32(ra) != FUNCION || ci >= TOPE || f >= TOPE || top >= TOPE || ci + CI_MIDE == L32(l + FIN_CI))
							break;
						uint8_t* const nuevo = ram + ci + CI_MIDE;
						if (ram[f + 6]) // one of the game's
						{
							if (static_cast<int32_t>(queda) <= 160)
								break;
							P32(l + TOP, top);
							P32(l + CI, ci + CI_MIDE);
							P32(l + BASE, aqui + 8);
							P32(nuevo + CI_BASE, aqui + 8);
							P32(nuevo + CI_TOP, top + 160);
							P32(nuevo + CI_ESTADO, 1);
							P32(e.marco + MARCO_PC, pc);
							// the frame of the function that would have called it
							uint8_t* const otro = e.marco - MARCO_LLAMA;
							const auto guarda = [&](uint32_t cual, uint64_t v) {
								Deja<uint64_t>(otro + 16 * cual, v);
								Deja<uint64_t>(otro + 16 * cual + 8, m.r[s0 + cual][1]);
							};
							const uint32_t quiere = dos() - 1;
							guarda(0, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(quiere))));
							guarda(1, k);
							guarda(2, aqui);
							guarda(3, static_cast<uint64_t>(base - ram));
							Deja<uint64_t>(otro + 64, static_cast<uint64_t>(d.dir[VUELVE_VM]));
							Pon(m, s0, quiere);
							Pon(m, s1, aqui - L32(l + 28));
							Pon(m, s2, aqui);
							Pon(m, s3, static_cast<uint32_t>(l - ram));
							Pon(m, s4, static_cast<uint32_t>(l - ram));
							Pon(m, s5, cl);
							Pon(m, s6, (i >> 24) * 8);
							Pon(m, s7, i >> 24);
							Pon(m, fp, op);
							Pon(m, sp, e.sp - MARCO_LLAMA);
							Pon(m, v0, aqui + 8);
							m.ciclos = ciclos + coste[C_LLAMA_C];
							return d.dir[LLAMA_C];
						}
						const uint32_t p = L32(ram + f + 12);
						if (p >= TOPE || ram[p + 70])
							break;
						const uint32_t mide = ram[p + 71] * 8, codigo = L32(ram + p + 12), consts = L32(ram + p + 8);
						if (static_cast<int32_t>(queda) <= static_cast<int32_t>(mide) || codigo >= TOPE || consts >= TOPE)
							break;
						P32(l + CI, ci + CI_MIDE);
						P32(l + BASE, aqui + 8);
						P32(nuevo + CI_BASE, aqui + 8);
						P32(nuevo + CI_TOP, aqui + 8 + mide);
						P32(nuevo + CI_ESTADO, 2);
						P32(nuevo + CI_PC, codigo);
						P32(nuevo + CI_DONDE, e.sp + MARCO_PC);
						P32(nuevo + CI_COLAS, 0);
						P32(ram + ci + CI_PC, pc);
						P32(ram + ci + CI_ESTADO, 12);
						ciclos += coste[C_LLAMA];
						for (uint32_t t = top; t < aqui + 8 + mide; t += 8)
						{
							P32(ram + t, NADA);
							ciclos += coste[C_LLAMA_NADA];
						}
						P32(l + TOP, aqui + 8 + mide);
						base = ra + 8;
						cl = f;
						k = consts;
						pc = codigo;
						continue;
					}
					case 27: // RETURN
					{
						const uint32_t ci = L32(l + CI), abierta = L32(l + ABIERTAS), b = uno(), aqui = static_cast<uint32_t>(ra - ram);
						if (ci >= TOPE || ci < CI_MIDE || abierta >= TOPE)
							break;
						if (abierta != 0)
						{
							if (L32(ram + abierta + 8) >= static_cast<uint32_t>(base - ram)) // someone keeps one of its variables
								break;
							ciclos += coste[C_REGRESA_CIERRA];
						}
						const uint8_t* const antes_ci = ram + ci - CI_MIDE;
						const bool sigue = (L32(antes_ci + CI_ESTADO) & 4) != 0;
						Funcion_ otra;
						if (sigue && (!otra.mira(ram, L32(antes_ci + CI_BASE), L32(antes_ci + CI_PC)) || L32(ram + ci + CI_BASE) - 8 >= TOPE || L32(l + TOP) >= TOPE))
							break;
						if (b)
							P32(l + TOP, aqui + b * 8 - 8);
						P32(ram + ci + CI_ESTADO, 8);
						P32(ram + ci + CI_PC, pc);
						if (!sigue)
						{
							for (uint32_t r = 0; r < 8; r++)
								std::memcpy(m.r[s0 + r], e.marco + 16 * r, 16);
							std::memcpy(m.r[fp], e.marco + 128, 16);
							m.r[ForjaMano::ra][0] = Lee<uint64_t>(e.marco + 144);
							Pon(m, sp, e.sp + MARCO);
							Pon(m, v0, aqui);
							m.ciclos = ciclos + coste[C_REGRESA_FIN];
							return 1;
						}
						ciclos += coste[C_REGRESA];
						Recoge(ram, l, ci, static_cast<int32_t>((L32(ram + otra.pc - 4) >> 6) & 511) - 1, aqui, ciclos);
						P32(ram + ci - CI_MIDE + CI_DONDE, e.sp + MARCO_PC);
						P32(ram + ci - CI_MIDE + CI_ESTADO, 2);
						pc = otra.pc;
						k = otra.k;
						cl = otra.cl;
						base = ram + otra.base;
						continue;
					}
					case 28: // FORLOOP
					{
						const uint32_t desde = L32(ra + 4), limite = L32(ra + 12), paso = L32(ra + 20);
						if (L32(ra) != NUMERO || L32(ra + 8) != NUMERO || L32(ra + 16) != NUMERO || !Finito(desde) || !Finito(limite) || !Finito(paso))
							break;
						const __m128 va_por = SumaFpu(F(desde), F(paso)), hasta = F(limite);
						if (!Finito(B(va_por)))
							break;
						if (_mm_ucomile_ss(F(paso), _mm_setzero_ps()) ? _mm_ucomilt_ss(va_por, hasta) : !_mm_ucomile_ss(va_por, hasta))
						{
							ciclos += coste[C_PASO_FIN];
							continue;
						}
						if (!va(largo()))
							break;
						P32(ra + 4, B(va_por));
						ciclos += coste[C_PASO];
						continue;
					}
					case 29: // TFORLOOP, with the two usual iterators: they are done here too
					{
						const uint32_t f = L32(ra + 4), ci = L32(l + CI), t = L32(ra + 12), cuantos = dos() + 1, g = L32(l + GLOBAL);
						if (L32(ra) != FUNCION || f >= TOPE || ci >= TOPE || g >= TOPE || L32(ra + 8) != TABLA || t >= TOPE || !ram[f + 6] || ci + CI_MIDE == L32(l + FIN_CI) || Lee<uint16_t>(l + CUANTAS_C) >= 190 ||
							L32(ram + g + 36) >= L32(ram + g + 32)) // (it would collect the garbage)
							break;
						uint8_t* const cb = ra + 16 + cuantos * 8; // the call: the iterator, the table, where it goes
						const uint32_t donde = static_cast<uint32_t>(cb - ram), quien = L32(ram + f + 12);
						const uint32_t luego = pc + ((L32(ram + pc) >> 6) & 0x3ffff) * 4 - 131070u * 4;
						if (static_cast<int32_t>(L32(l + ULTIMO) - (donde + 24)) <= 160 || quien == 0 || luego >= TOPE)
							break;
						uint64_t clave, valor;
						bool hay = true;
						if (quien == d.dir[ITERA]) // 1, 2, 3...: until there is none
						{
							const uint32_t antes_n = L32(ra + 20), n = B(SumaFpu(F(antes_n), _mm_set_ss(1.0f)));
							const int32_t entero = _mm_cvttss_si32(F(n));
							if (L32(ra + 16) != NUMERO || !Finito(antes_n) || entero == INT32_MIN)
								break;
							ciclos += coste[C_ITERA] + (_mm_ucomieq_ss(F(antes_n), _mm_setzero_ps()) ? coste[C_ITERA_CERO] : 0);
							const uint8_t* const v = PorEntero(ram, t, entero, ciclos);
							if (!v)
								break;
							clave = Valor(NUMERO, n);
							valor = Lee<uint64_t>(v);
							hay = static_cast<uint32_t>(valor) != NADA;
							if (!hay)
								ciclos += coste[C_ITERA_NADA];
							Copia(cb + 16, ra + 16);
							Deja<uint64_t>(cb + 24, clave);
							Deja<uint64_t>(cb + 32, valor);
						}
						else if (quien == d.dir[SIGUIENTE]) // the one after this key, the list first and then the nodes
						{
							const uint32_t tipo = L32(ra + 16), v = L32(ra + 20), lista = L32(ram + t + 12), nodos = L32(ram + t + 16), en_nodos = 1u << (ram[t + 7] & 31);
							const int32_t en_lista = Lee<int32_t>(ram + t + 28);
							if (en_lista < 0 || en_lista > 0x100000 || en_nodos > 0x10000 || lista >= TOPE || nodos >= TOPE || lista + en_lista * 8 >= TOPE || nodos + en_nodos * 20 >= TOPE)
								break;
							uint32_t k_ = 0; // the first to look at
							ciclos += coste[C_SIGUIENTE];
							if (tipo != NADA)
							{
								const int32_t entero = tipo == NUMERO ? Entero(v) : 0;
								if (entero > 0 && entero <= en_lista)
									k_ = entero;
								else
								{
									if (entero == INT32_MIN)
										break;
									const uint8_t* const p = PorClave(ram, t, ra + 16, ciclos);
									if (!p || p == NO_ESTA)
										break;
									k_ = en_lista + (static_cast<uint32_t>(p - ram) - 8 - nodos) / 20 + 1;
									ciclos += coste[C_SIGUIENTE_BUSCA];
								}
							}
							for (; k_ < static_cast<uint32_t>(en_lista) && L32(ram + lista + k_ * 8) == NADA; k_++)
								ciclos += coste[C_SIGUIENTE_PASO];
							if (k_ < static_cast<uint32_t>(en_lista))
							{
								clave = Valor(NUMERO, B(_mm_cvtsi32_ss(_mm_setzero_ps(), static_cast<int>(k_ + 1))));
								valor = Lee<uint64_t>(ram + lista + k_ * 8);
								ciclos += coste[C_SIGUIENTE_LISTA];
							}
							else
							{
								k_ -= en_lista;
								for (; k_ < en_nodos && L32(ram + nodos + k_ * 20 + 8) == NADA; k_++)
									ciclos += coste[C_SIGUIENTE_PASO_N];
								if (k_ < en_nodos)
								{
									clave = Lee<uint64_t>(ram + nodos + k_ * 20);
									valor = Lee<uint64_t>(ram + nodos + k_ * 20 + 8);
									ciclos += coste[C_SIGUIENTE_NODO];
								}
								else
								{
									hay = false;
									ciclos += coste[C_SIGUIENTE_NADA];
								}
							}
							if (hay)
							{
								Deja<uint64_t>(cb + 16, clave);
								Deja<uint64_t>(cb + 24, valor);
							}
							else
							{
								clave = Valor(NADA, v); // it gives a nil: on the key, whose value stays
								Deja<uint64_t>(cb + 16, clave);
							}
						}
						else
							break;
						uint8_t* const nuevo = ram + ci + CI_MIDE;
						P32(nuevo + CI_BASE, donde + 8);
						P32(nuevo + CI_TOP, donde + 24 + 160);
						P32(nuevo + CI_ESTADO, 1);
						Copia(cb + 8, ra + 8);
						// the results on the iterator's place, then to the variables
						const uint32_t da = hay ? 2 : quien == d.dir[SIGUIENTE] ? 1 : 0;
						Copia(cb, ra);
						for (uint32_t j = 0; j < cuantos; j++)
						{
							if (j < da)
								Deja<uint64_t>(cb + j * 8, j == 0 ? clave : valor);
							else
								P32(cb + j * 8, NADA);
						}
						for (uint32_t j = cuantos; j-- > 0;)
							Copia(ra + 16 + j * 8, cb + j * 8);
						P32(l + TOP, L32(ram + ci + CI_TOP));
						ciclos += coste[C_VUELTA] + cuantos * (coste[C_VUELTA_COPIA] + coste[da ? C_RESULTADO : C_RESULTADO_NADA]);
						if (hay)
						{
							pc = luego;
							ciclos += coste[C_VUELTA_SALTA];
						}
						else
						{
							pc += 4;
							ciclos += coste[C_VUELTA_FIN];
						}
						continue;
					}
					case 31: // SETLIST
					{
						const uint32_t t = L32(ra + 4), cuantos = (largo() & 31) + 1, de = largo() & ~31u;
						if (L32(ra) != TABLA || t >= TOPE || Lee<int32_t>(ram + t + 28) < static_cast<int32_t>(de + cuantos) || L32(ram + t + 12) >= TOPE || L32(ram + t + 12) + (de + cuantos) * 8 >= TOPE)
							break;
						uint8_t* const lista = ram + L32(ram + t + 12) + de * 8;
						for (uint32_t n = cuantos; n > 0; n--)
							Copia(lista + (n - 1) * 8, ra + n * 8);
						ciclos += coste[C_LISTA] + cuantos * coste[C_LISTA_OTRA];
						continue;
					}
					case 30: // TFORPREP
						if (L32(ra) == TABLA)
							break;
						ciclos += coste[C_PREPARA];
						if (!va(largo()))
							break;
						continue;
					default:
						break;
				}
				// the game's code does this one: from its own place, as if it had just looked up what it is
				P32(e.marco + MARCO_PC, pc);
				Pon(m, s0, i);
				Pon(m, s1, k);
				Pon(m, s2, static_cast<uint32_t>(ra - ram));
				Pon(m, s3, static_cast<uint32_t>(base - ram));
				Pon(m, s4, static_cast<uint32_t>(l - ram));
				Pon(m, s5, cl);
				Pon(m, s6, (i >> 24) * 8);
				Pon(m, s7, i >> 24);
				Pon(m, fp, op);
				Pon(m, sp, e.sp);
				m.ciclos = antes + coste[C_LAZO];
				return d.dir[MAQUINA] + SITIOS[op];
			}
		}
		// All the code that is done here, known by its fingerprints from the loop's function on; and what each piece costs.
		inline bool Conoce(const Codigo& c, uint32_t vm, Datos& d)
		{
			Firma a, b, f, x;
			if (!c.es(vm, 401, 0x8ac6bacecc8e3b71ull, a) || !c.es(vm + 401 * 4, 400, 0xef6744f91ad9763dull, b) || !c.es(vm + 801 * 4, 438, 0x01ec8381a036afc5ull, f))
				return false;
			const uint32_t tabla = a.dir[2], texto = a.dir[3], indice = a.dir[4], lee = a.dir[5], guarda = a.dir[8], igual = b.dir[9], menor = b.dir[10], menor_i = b.dir[11], llama = f.dir[0], recoge = f.dir[1], cierra = f.dir[2], pone_n = f.dir[19];
			if (a.dir[12] != texto || a.dir[6] != indice || a.dir[13] != indice || a.dir[9] != guarda || f.dir[4] != recoge || f.dir[3] != cierra)
				return false;
			const uint32_t* const sitios = c.lee(tabla, 35);
			if (!sitios)
				return false;
			for (int i = 0; i < 35; i++)
				if (sitios[i] != vm + SITIOS[i])
					return false;
			if (!c.es(texto, 27, 0x2e90d5e9a70010a7ull, x) || !c.es(lee, 30, 0xb8d38856a6e6faadull, x) || x.dir[0] != texto)
				return false;
			const uint32_t numero = x.dir[1];
			if (!c.es(numero, 37, 0x3c822196fa42b6a8ull, x))
				return false;
			const uint32_t reparte = x.dir[0];
			if (!c.es(reparte, 29, 0x9a5e0294e6792645ull, x))
				return false;
			const uint32_t copia = x.dir[0];
			if (!c.es(copia, 44, 0x4182f5c79ee46fc8ull, x) || !c.es(guarda, 84, 0x804086344612898dull, x))
				return false;
			const uint32_t pone = x.dir[0], meta = x.dir[1];
			if (!c.es(pone, 46, 0x8ff280ddc88e2a54ull, x) || x.dir[0] != lee || !c.es(meta, 23, 0x7f1cd691502909f6ull, x) || x.dir[0] != texto || !c.es(indice, 47, 0x23a553a10194c20aull, x) || x.dir[0] != meta)
				return false;
			const uint32_t trepa = x.dir[3];
			if (!c.es(trepa, 43, 0xa489aa2eeb45cec6ull, x) || x.dir[2] != lee || x.dir[3] != indice)
				return false;
			Firma y;
			if (!c.es(igual, 96, 0x93b76f2e5bd87ebcull, y) || !c.es(menor, 49, 0x074bc92434ae6529ull, x) || !c.es(menor_i, 61, 0xbd12bb41fb50428bull, x) || !c.es(cierra, 29, 0xd8cf681f1ad5b088ull, x) || !c.es(pone_n, 32, 0x250b9c88421a3cfbull, x) || x.dir[0] != numero)
				return false;
			const uint32_t* const tipos = c.lee(y.dir[0], 8);
			constexpr uint16_t POR_TIPO[8] = {0x48, 0x70, 0x84, 0x50, 0xf0, 0xc4, 0xf0, 0x98};
			for (int i = 0; i < 8; i++)
				if (!tipos || tipos[i] != igual + POR_TIPO[i])
					return false;
			if (!c.es(llama, 118, 0x61e39e0c0ee87607ull, x) || !c.es(recoge, 49, 0x0a4f24ba4918db1dull, x))
				return false;
			d.dir[MAQUINA] = vm;
			d.dir[LAZO] = vm + 0x98;
			d.dir[LLAMA_C] = llama + 0x1a0;
			d.dir[VUELVE_VM] = vm + 0xd2c;
			// the two usual iterators, if they are where they were; without them their loops are the game's
			const uint32_t itera = vm - 0x9a20, siguiente = vm - 0x98c0;
			uint32_t a_numero = 0, exige = 0, tipo = 0, mete_n = 0, trae = 0, pos = 0, pos_2 = 0, pos_neg = 0, fija = 0, otro = 0, mete_nada = 0, sigue = 0, donde = 0, en_lista_ = 0, llamada = llama - 0x240;
			const auto iteradores = [&] {
				if (!c.es(llamada, 55, 0x61e44d102fcbc84cull, x) || x.dir[3] != llama || x.dir[5] != recoge || !c.es(itera, 62, 0x0fbf2d85348e8d65ull, x))
					return false;
				a_numero = x.dir[0], exige = x.dir[1], tipo = x.dir[2], mete_n = x.dir[7], trae = x.dir[9];
				if (x.dir[8] != mete_n || x.dir[10] != tipo || !c.es(siguiente, 24, 0x3bbd860ad15877ccull, x) || x.dir[0] != exige)
					return false;
				fija = x.dir[1], otro = x.dir[2], mete_nada = x.dir[3];
				if (!c.es(a_numero, 22, 0x6cdad24a7dc7ba10ull, x))
					return false;
				pos = x.dir[0];
				if (!c.es(exige, 21, 0xc614db8a2982a983ull, x) || x.dir[0] != tipo || !c.es(tipo, 10, 0x1d4abc12b38f7258ull, x) || x.dir[0] != pos || !c.es(mete_n, 8, 0x05d83947f5206390ull, x) || !c.es(trae, 23, 0x83c9afb86e494de6ull, x) || x.dir[1] != numero)
					return false;
				pos_2 = x.dir[0];
				if (!c.es(pos, 19, 0xba42b2cf10958e6bull, x))
					return false;
				pos_neg = x.dir[0];
				if (!c.es(pos_neg, 29, 0xb83438a013e8c1f3ull, x) || !c.es(pos_2, 13, 0xb0cb8154512fbed5ull, x) || !c.es(fija, 21, 0x2f0e37f692b9b67cull, x) || !c.es(mete_nada, 6, 0xb79ce677c4a05605ull, x) || !c.es(otro, 22, 0x91ac05b0ad2437c7ull, x) || x.dir[0] != pos_2)
					return false;
				sigue = x.dir[1];
				if (!c.es(sigue, 65, 0xe5267d476dd8d670ull, x))
					return false;
				donde = x.dir[0];
				if (!c.es(donde, 46, 0x4d752f2b58b1614full, x) || x.dir[1] != lee)
					return false;
				en_lista_ = x.dir[0];
				return c.es(en_lista_, 22, 0xc86bb2a98de5b5dcull, x);
			};
			const bool con_iteradores = iteradores();
			d.dir[ITERA] = con_iteradores ? itera : 0;
			d.dir[SIGUIENTE] = con_iteradores ? siguiente : 0;
			struct Tramo { uint32_t de, a; };
			// what some code costs: its pieces, each a block
			const auto b_ = [&](std::initializer_list<Tramo> t) {
				uint32_t n = 0;
				for (const Tramo& p : t)
				{
					uint32_t octavos = 0;
					for (uint32_t w = p.de; w <= p.a; w += 4)
						octavos += c.ciclos(*c.lee(w, 1));
					n += c.escala(octavos);
				}
				return n;
			};
			uint32_t* const s = s_coste;
			const uint32_t lazo = b_({{vm + 0x98, vm + 0xbc}}) + b_({{vm + 0x120, vm + 0x150}});
			s[C_LAZO] = lazo;
			s[C_ENTRA] = b_({{vm + 0x0, vm + 0x44}}) + b_({{vm + 0x68, vm + 0x94}});
			s[C_MUEVE] = lazo + b_({{vm + 0x154, vm + 0x174}});
			s[C_CONSTANTE] = lazo + b_({{vm + 0x178, vm + 0x19c}});
			s[C_LOGICO] = b_({{vm + 0x9c, vm + 0xbc}}) + b_({{vm + 0x120, vm + 0x150}}) + b_({{vm + 0x1a0, vm + 0x1c0}});
			s[C_LOGICO_SALTA] = lazo + b_({{vm + 0x1a0, vm + 0x1bc}, {vm + 0x1c4, vm + 0x1d0}});
			s[C_NADAS] = lazo + b_({{vm + 0x1d4, vm + 0x1fc}}) + b_({{vm + 0x200, vm + 0x204}});
			s[C_NADAS_OTRA] = b_({{vm + 0x1e4, vm + 0x1fc}});
			s[C_DE_FUERA] = lazo + b_({{vm + 0x208, vm + 0x230}});
			s[C_A_FUERA] = lazo + b_({{vm + 0x39c, vm + 0x3c4}});
			s[C_TEXTO_1] = b_({{texto + 0x0, texto + 0x34}, {texto + 0x3c, texto + 0x4c}, {texto + 0x64, texto + 0x68}});
			s[C_TEXTO_OTRO] = b_({{texto + 0x34, texto + 0x34}, {texto + 0x3c, texto + 0x44}}) + b_({{texto + 0x50, texto + 0x58}});
			s[C_TEXTO_AJENO] = b_({{texto + 0x34, texto + 0x38}}) + b_({{texto + 0x54, texto + 0x58}});
			s[C_TEXTO_NO] = b_({{texto + 0x5c, texto + 0x68}}) - b_({{texto + 0x34, texto + 0x34}, {texto + 0x3c, texto + 0x4c}, {texto + 0x64, texto + 0x68}}) - b_({{texto + 0x58, texto + 0x58}});
			s[C_CLAVE_TEXTO] = b_({{lee + 0x0, lee + 0x10}, {lee + 0x18, lee + 0x20}}) + b_({{lee + 0x2c, lee + 0x30}}) + b_({{lee + 0x34, lee + 0x38}, {lee + 0x70, lee + 0x74}});
			const uint32_t clave_n = b_({{lee + 0x0, lee + 0x14}}) + b_({{lee + 0x3c, lee + 0x50}}) + b_({{lee + 0x54, lee + 0x58}}) + b_({{lee + 0x5c, lee + 0x60}, {lee + 0x6c, lee + 0x74}});
			const uint32_t en_lista = b_({{numero + 0x0, numero + 0xc}, {numero + 0x10, numero + 0x1c}, {numero + 0x20, numero + 0x30}}) + b_({{numero + 0x84, numero + 0x90}});
			s[C_CLAVE_N] = clave_n;
			s[C_EN_LISTA] = en_lista;
			s[C_EN_NODOS] = b_({{numero + 0x0, numero + 0xc}, {numero + 0x10, numero + 0x1c}}) + b_({{numero + 0x34, numero + 0x44}}) + b_({{reparte + 0x0, reparte + 0x2c}}) + b_({{copia + 0x0, copia + 0xc}}) + b_({{copia + 0x7c, copia + 0xa4}}) + 3 * b_({{copia + 0x8c, copia + 0xa4}}) + b_({{copia + 0xa8, copia + 0xac}}) +
			                    b_({{reparte + 0x30, reparte + 0x70}}) + b_({{numero + 0x48, numero + 0x50}, {numero + 0x58, numero + 0x64}}) + b_({{numero + 0x68, numero + 0x6c}, {numero + 0x84, numero + 0x90}});
			s[C_NUMERO_DISTINTO] = b_({{numero + 0x50, numero + 0x50}, {numero + 0x58, numero + 0x64}}) + b_({{numero + 0x70, numero + 0x78}});
			s[C_NUMERO_OTRO] = b_({{numero + 0x50, numero + 0x54}}) + b_({{numero + 0x74, numero + 0x78}});
			s[C_NUMERO_NO] = b_({{numero + 0x7c, numero + 0x90}}) - b_({{numero + 0x50, numero + 0x50}, {numero + 0x58, numero + 0x64}}) - b_({{numero + 0x68, numero + 0x6c}, {numero + 0x84, numero + 0x90}});
			s[C_SIN_META] = b_({{indice + 0x0, indice + 0x40}, {indice + 0x54, indice + 0x54}, {indice + 0x5c, indice + 0x64}, {indice + 0xa0, indice + 0xb8}});
			const uint32_t busca_meta = b_({{meta + 0x0, meta + 0x1c}}) + b_({{meta + 0x20, meta + 0x58}}), fin_guarda = b_({{guarda + 0x128, guarda + 0x14c}});
			s[C_META] = b_({{indice + 0x0, indice + 0x38}}) + b_({{indice + 0x44, indice + 0x50}}) + busca_meta + b_({{indice + 0x54, indice + 0x54}, {indice + 0x5c, indice + 0x64}, {indice + 0xa0, indice + 0xb8}});
			s[C_SUBE] = b_({{indice + 0x0, indice + 0x38}}) + b_({{indice + 0x44, indice + 0x50}}) + b_({{meta + 0x0, meta + 0x1c}}) + b_({{meta + 0x20, meta + 0x28}}) + b_({{meta + 0x48, meta + 0x58}}) + b_({{indice + 0x54, indice + 0x58}}) + b_({{indice + 0x68, indice + 0x6c}}) + b_({{indice + 0x90, indice + 0x9c}}) + b_({{trepa + 0x0, trepa + 0x2c}}) +
			            b_({{trepa + 0x3c, trepa + 0x44}, {trepa + 0x4c, trepa + 0x54}}) + b_({{trepa + 0x58, trepa + 0x60}}) + b_({{trepa + 0x78, trepa + 0x7c}, {trepa + 0x94, trepa + 0xa8}}) + b_({{indice + 0xa0, indice + 0xb8}}) - s[C_META];
			s[C_SUBE_NADA] = b_({{trepa + 0x64, trepa + 0x74}});
			s[C_SIN_META_PON] = b_({{guarda + 0x5c, guarda + 0x74}, {guarda + 0x7c, guarda + 0x80}, {guarda + 0x94, guarda + 0x94}, {guarda + 0x9c, guarda + 0xac}}) + fin_guarda;
			s[C_META_PON] = b_({{guarda + 0x5c, guarda + 0x78}}) + b_({{guarda + 0x84, guarda + 0x8c}}) + busca_meta + b_({{guarda + 0x90, guarda + 0x94}, {guarda + 0x9c, guarda + 0xac}}) + fin_guarda;
			s[C_GUARDA_NADA] = b_({{guarda + 0x0, guarda + 0x40}, {guarda + 0x48, guarda + 0x58}}) + b_({{pone + 0x0, pone + 0x28}}) + b_({{pone + 0x2c, pone + 0x40}}) + b_({{pone + 0xa4, pone + 0xb4}});
			s[C_GUARDA] = s[C_GUARDA_NADA] + b_({{guarda + 0x5c, guarda + 0x64}}) + b_({{guarda + 0x9c, guarda + 0xac}}) + fin_guarda;
			s[C_GLOBAL] = lazo + b_({{vm + 0x234, vm + 0x250}}) + b_({{vm + 0x254, vm + 0x258}, {vm + 0x260, vm + 0x26c}});
			s[C_GLOBAL_NADA] = lazo + b_({{vm + 0x234, vm + 0x250}}) + b_({{vm + 0x254, vm + 0x25c}}) + b_({{vm + 0x274, vm + 0x280}}) + b_({{vm + 0x284, vm + 0x29c}});
			s[C_LEE] = lazo + b_({{vm + 0x2a0, vm + 0x2c8}, {vm + 0x2d8, vm + 0x2e0}, {vm + 0x2e8, vm + 0x2f0}}) + b_({{vm + 0x2f4, vm + 0x2f8}, {vm + 0x300, vm + 0x30c}});
			s[C_LEE_NADA] = lazo + b_({{vm + 0x2a0, vm + 0x2c8}, {vm + 0x2d8, vm + 0x2e0}, {vm + 0x2e8, vm + 0x2f0}}) + b_({{vm + 0x2f4, vm + 0x2fc}}) + b_({{vm + 0x314, vm + 0x320}}) + b_({{vm + 0x324, vm + 0x33c}});
			s[C_PON_GLOBAL] = lazo + b_({{vm + 0x370, vm + 0x390}}) + b_({{vm + 0x394, vm + 0x398}});
			s[C_PON] = lazo + b_({{vm + 0x3c8, vm + 0x3d4}, {vm + 0x3dc, vm + 0x3e4}, {vm + 0x3f4, vm + 0x400}, {vm + 0x408, vm + 0x410}, {vm + 0x420, vm + 0x428}}) + b_({{vm + 0x42c, vm + 0x430}});
			const uint32_t yo = lazo + b_({{vm + 0x48c, vm + 0x4b4}, {vm + 0x4c4, vm + 0x4d0}}) + b_({{vm + 0x4e0, vm + 0x4f4}, {vm + 0x4fc, vm + 0x504}});
			s[C_YO] = yo + b_({{vm + 0x508, vm + 0x50c}, {vm + 0x514, vm + 0x520}});
			s[C_YO_NADA] = yo + b_({{vm + 0x508, vm + 0x510}}) + b_({{vm + 0x528, vm + 0x534}}) + b_({{vm + 0x538, vm + 0x550}});
			s[C_CUENTA] = lazo + b_({{vm + 0x584, vm + 0x590}, {vm + 0x598, vm + 0x5a0}, {vm + 0x5b0, vm + 0x5bc}, {vm + 0x5c4, vm + 0x5cc}, {vm + 0x5dc, vm + 0x5e4}, {vm + 0x5ec, vm + 0x60c}});
			s[C_POR] = lazo + b_({{vm + 0x6cc, vm + 0x6d8}, {vm + 0x6e0, vm + 0x6e8}, {vm + 0x6f8, vm + 0x704}, {vm + 0x70c, vm + 0x714}, {vm + 0x724, vm + 0x72c}, {vm + 0x734, vm + 0x754}});
			s[C_MENOS] = lazo + b_({{vm + 0x88c, vm + 0x8a8}}) + b_({{vm + 0x8c0, vm + 0x8d4}});
			s[C_NO] = lazo + b_({{vm + 0x914, vm + 0x92c}}) + b_({{vm + 0x958, vm + 0x968}}); // and what its type takes, as C_PRUEBA
			s[C_SALTA] = lazo + b_({{vm + 0x9d4, vm + 0x9fc}});
			s[C_IGUAL_OTRO] = lazo + b_({{vm + 0xa00, vm + 0xa1c}, {vm + 0xa2c, vm + 0xa38}, {vm + 0xa40, vm + 0xa48}, {vm + 0xa58, vm + 0xa64}});
			s[C_IGUAL_MISMO] = lazo + b_({{vm + 0xa00, vm + 0xa1c}, {vm + 0xa2c, vm + 0xa38}, {vm + 0xa40, vm + 0xa48}, {vm + 0xa58, vm + 0xa60}, {vm + 0xa68, vm + 0xa6c}, {vm + 0xa74, vm + 0xa78}, {vm + 0xa84, vm + 0xa88}, {vm + 0xa90, vm + 0xa94}, {vm + 0xaa0, vm + 0xaa4}}) +
			                   b_({{igual + 0x0, igual + 0x44}}) + b_({{igual + 0x50, igual + 0x60}}) + b_({{igual + 0x68, igual + 0x6c}}) + b_({{igual + 0x168, igual + 0x17c}}) + b_({{vm + 0xaa8, vm + 0xab4}});
			s[C_IGUAL_SI] = b_({{vm + 0xab8, vm + 0xabc}}) + b_({{vm + 0xad4, vm + 0xafc}});
			s[C_IGUAL_NO] = b_({{vm + 0xab8, vm + 0xab8}, {vm + 0xac0, vm + 0xacc}});
			s[C_MENOR] = lazo + b_({{vm + 0xb00, vm + 0xb0c}, {vm + 0xb14, vm + 0xb1c}, {vm + 0xb2c, vm + 0xb38}, {vm + 0xb40, vm + 0xb48}, {vm + 0xb58, vm + 0xb5c}}) + b_({{menor + 0x0, menor + 0x28}}) + b_({{menor + 0x3c, menor + 0x40}, {menor + 0x48, menor + 0x58}}) + b_({{menor + 0x60, menor + 0x64}}) + b_({{menor + 0xac, menor + 0xc0}});
			s[C_MENOR_SI] = b_({{vm + 0xb60, vm + 0xb64}}) + b_({{vm + 0xb7c, vm + 0xba4}});
			s[C_MENOR_NO] = b_({{vm + 0xb60, vm + 0xb60}, {vm + 0xb68, vm + 0xb74}});
			s[C_PRUEBA_SI] = lazo + b_({{vm + 0xc50, vm + 0xc68}}) + b_({{vm + 0xc94, vm + 0xca4}}) + b_({{vm + 0xcbc, vm + 0xcf4}});
			s[C_PRUEBA_NO] = lazo + b_({{vm + 0xc50, vm + 0xc68}}) + b_({{vm + 0xc94, vm + 0xca0}}) + b_({{vm + 0xca8, vm + 0xcb4}});
			s[C_PRUEBA_NADA] = 0;
			s[C_PRUEBA_ALGO] = b_({{vm + 0xc6c, vm + 0xc78}}) + b_({{vm + 0xc88, vm + 0xc8c}});
			s[C_PRUEBA_LOGICO] = s[C_PRUEBA_ALGO] + b_({{vm + 0xc7c, vm + 0xc84}});
			const uint32_t paso = lazo + b_({{vm + 0xf08, vm + 0xf18}}) + b_({{vm + 0xf2c, vm + 0xf38}}) + b_({{vm + 0xf64, vm + 0xf6c}}) + b_({{vm + 0xf98, vm + 0xfac}}) + b_({{vm + 0xfb0, vm + 0xfb8}});
			s[C_PASO] = paso + b_({{vm + 0xfd8, vm + 0x100c}});
			s[C_PASO_FIN] = paso + b_({{vm + 0xfbc, vm + 0xfc4}, {vm + 0xfd8, vm + 0xfdc}});
			s[C_LISTA] = lazo + b_({{vm + 0x1178, vm + 0x1184}}) + b_({{vm + 0x1194, vm + 0x11b0}, {vm + 0x11dc, vm + 0x11e4}, {vm + 0x1214, vm + 0x1218}}) + b_({{vm + 0x121c, vm + 0x1220}});
			s[C_LISTA_OTRA] = b_({{vm + 0x11ec, vm + 0x11fc}}) + b_({{vm + 0x1200, vm + 0x1218}}) + b_({{pone_n + 0x0, pone_n + 0x28}}) + en_lista + b_({{pone_n + 0x2c, pone_n + 0x40}, {pone_n + 0x6c, pone_n + 0x7c}});
			s[C_PREPARA] = lazo + b_({{vm + 0x10f8, vm + 0x1104}}) + b_({{vm + 0x1150, vm + 0x1174}});
			const uint32_t llamar = lazo + b_({{vm + 0xcf8, vm + 0xd00}, {vm + 0xd08, vm + 0xd28}}) + b_({{llama + 0x0, llama + 0x30}}) + b_({{llama + 0x40, llama + 0x50}});
			s[C_LLAMA] = llamar + b_({{llama + 0x60, llama + 0x64}, {llama + 0x6c, llama + 0x78}}) + b_({{llama + 0x90, llama + 0xa8}}) + b_({{llama + 0xb8, llama + 0xf8}, {llama + 0x108, llama + 0x118}}) + b_({{llama + 0x11c, llama + 0x124}}) + b_({{llama + 0x1bc, llama + 0x1d4}}) + b_({{vm + 0xd2c, vm + 0xd30}}) + b_({{vm + 0xd90, vm + 0xd90}, {vm + 0xd98, vm + 0xdb0}}) +
			             b_({{vm + 0x30, vm + 0x44}}) + b_({{vm + 0x68, vm + 0x94}});
			s[C_LLAMA_NADA] = b_({{llama + 0xfc, llama + 0x118}});
			s[C_LLAMA_C] = llamar + b_({{llama + 0x60, llama + 0x68}}) + b_({{llama + 0x128, llama + 0x138}}) + b_({{llama + 0x14c, llama + 0x188}});
			s[C_VUELVE_C] = b_({{llama + 0x1b0, llama + 0x1d4}}) + b_({{vm + 0xd2c, vm + 0xd2c}, {vm + 0xd34, vm + 0xd40}}) + b_({{vm + 0xd68, vm + 0xd70}}) + b_({{vm + 0xd74, vm + 0xd78}});
			s[C_DEVUELVE] = b_({{recoge + 0x0, recoge + 0x20}}) + b_({{recoge + 0x30, recoge + 0x4c}, {recoge + 0x70, recoge + 0x74}}) + b_({{recoge + 0x9c, recoge + 0xc0}});
			s[C_DEVUELVE_MULTI] = b_({{vm + 0xd7c, vm + 0xd88}});
			s[C_RESULTADO] = b_({{recoge + 0x50, recoge + 0x70}, {recoge + 0x78, recoge + 0x84}});
			s[C_RESULTADO_NADA] = b_({{recoge + 0x90, recoge + 0xa8}});
			s[C_REGRESA] = lazo + b_({{vm + 0xe60, vm + 0xe8c}}) + b_({{vm + 0xea0, vm + 0xec0}}) + b_({{vm + 0xed0, vm + 0xeec}}) + b_({{vm + 0xef0, vm + 0xef4}}) + b_({{vm + 0x64, vm + 0x94}});
			s[C_REGRESA_CIERRA] = b_({{vm + 0xe90, vm + 0xe9c}}) + b_({{cierra + 0x0, cierra + 0x18}, {cierra + 0x44, cierra + 0x48}, {cierra + 0x50, cierra + 0x58}, {cierra + 0x60, cierra + 0x70}});
			s[C_REGRESA_FIN] = lazo + b_({{vm + 0xe60, vm + 0xe8c}}) + b_({{vm + 0xea0, vm + 0xebc}, {vm + 0xec4, vm + 0xec8}}) + b_({{vm + 0x132c, vm + 0x1358}});
			if (!con_iteradores)
				return true;
			s[C_VUELTA] = lazo + b_({{vm + 0x1010, vm + 0x1068}}) + b_({{llamada + 0x0, llamada + 0x34}}) + b_({{llamada + 0x6c, llamada + 0x74}}) + b_({{llama + 0x0, llama + 0x30}}) + b_({{llama + 0x40, llama + 0x50}}) + b_({{llama + 0x60, llama + 0x68}}) + b_({{llama + 0x128, llama + 0x138}}) + b_({{llama + 0x14c, llama + 0x188}}) + b_({{llama + 0x1a0, llama + 0x1ac}}) +
			              b_({{llama + 0x1b0, llama + 0x1d4}}) + b_({{llamada + 0x78, llamada + 0x7c}}) + b_({{llamada + 0x8c, llamada + 0x94}}) + s[C_DEVUELVE] + b_({{llamada + 0x98, llamada + 0xb8}}) + b_({{llamada + 0xc8, llamada + 0xd8}}) + b_({{vm + 0x106c, vm + 0x1084}});
			s[C_VUELTA_COPIA] = b_({{vm + 0x1088, vm + 0x10a8}});
			s[C_VUELTA_SALTA] = b_({{vm + 0x10ac, vm + 0x10b4}}) + b_({{vm + 0x10cc, vm + 0x10f4}});
			s[C_VUELTA_FIN] = b_({{vm + 0x10ac, vm + 0x10b0}, {vm + 0x10b8, vm + 0x10c4}});
			const uint32_t en_pila = b_({{pos + 0x0, pos + 0x28}}) + b_({{pos + 0x30, pos + 0x34}, {pos + 0x44, pos + 0x48}}), en_pila_2 = b_({{pos_2 + 0x0, pos_2 + 0x1c}, {pos_2 + 0x28, pos_2 + 0x30}});
			const uint32_t dice_tipo = b_({{tipo + 0x0, tipo + 0xc}}) + b_({{tipo + 0x10, tipo + 0x14}}) + b_({{tipo + 0x1c, tipo + 0x24}}), lo_exige = b_({{exige + 0x0, exige + 0x20}}) + dice_tipo + en_pila + b_({{exige + 0x24, exige + 0x28}}) + b_({{exige + 0x40, exige + 0x50}});
			s[C_ITERA] = b_({{itera + 0x0, itera + 0x18}}) + b_({{a_numero + 0x0, a_numero + 0xc}}) + en_pila + b_({{a_numero + 0x10, a_numero + 0x24}}) + b_({{a_numero + 0x4c, a_numero + 0x54}}) + b_({{itera + 0x1c, itera + 0x2c}}) + lo_exige + b_({{itera + 0x30, itera + 0x40}}) + b_({{itera + 0x9c, itera + 0xb0}}) + b_({{mete_n + 0x0, mete_n + 0x1c}}) +
			             b_({{itera + 0xb4, itera + 0xc4}}) + b_({{trae + 0x0, trae + 0x18}}) + en_pila_2 + b_({{trae + 0x1c, trae + 0x24}}) + b_({{trae + 0x28, trae + 0x58}}) + b_({{itera + 0xc8, itera + 0xd0}}) + dice_tipo + b_({{pos + 0x0, pos + 0x8}}) + b_({{pos + 0x38, pos + 0x3c}}) +
			             b_({{pos_neg + 0x0, pos_neg + 0x4}, {pos_neg + 0xc, pos_neg + 0x18}}) + b_({{pos_neg + 0x6c, pos_neg + 0x70}}) + b_({{pos + 0x40, pos + 0x48}}) + b_({{itera + 0xd4, itera + 0xd8}}) + b_({{itera + 0xe4, itera + 0xf4}});
			s[C_ITERA_CERO] = b_({{itera + 0x44, itera + 0x4c}}) + dice_tipo + en_pila + b_({{itera + 0x50, itera + 0x58}});
			s[C_ITERA_NADA] = b_({{itera + 0xdc, itera + 0xe0}});
			const uint32_t en_su_sitio = b_({{en_lista + 0x0, en_lista + 0x8}, {en_lista + 0x10, en_lista + 0x28}}) + b_({{en_lista + 0x2c, en_lista + 0x48}, {en_lista + 0x50, en_lista + 0x54}}) + b_({{donde + 0x38, donde + 0x38}, {donde + 0x40, donde + 0x54}}) + b_({{donde + 0xa8, donde + 0xbc}});
			s[C_SIGUIENTE] = b_({{siguiente + 0x0, siguiente + 0x18}}) + lo_exige + b_({{siguiente + 0x1c, siguiente + 0x24}}) + b_({{fija + 0x0, fija + 0x0}, {fija + 0x8, fija + 0xc}, {fija + 0x1c, fija + 0x2c}, {fija + 0x34, fija + 0x38}, {fija + 0x4c, fija + 0x50}}) + b_({{siguiente + 0x28, siguiente + 0x30}}) + b_({{otro + 0x0, otro + 0x10}}) + en_pila_2 + b_({{otro + 0x14, otro + 0x24}}) +
			                 b_({{otro + 0x28, otro + 0x28}, {otro + 0x30, otro + 0x3c}, {otro + 0x48, otro + 0x54}}) + b_({{sigue + 0x0, sigue + 0x18}}) + b_({{donde + 0x0, donde + 0x24}}) + b_({{donde + 0x30, donde + 0x34}}) + en_su_sitio + b_({{sigue + 0x1c, sigue + 0x24}}) + b_({{sigue + 0xf0, sigue + 0x100}}) + b_({{siguiente + 0x34, siguiente + 0x34}, {siguiente + 0x3c, siguiente + 0x40}, {siguiente + 0x50, siguiente + 0x5c}});
			s[C_SIGUIENTE_BUSCA] = b_({{en_lista + 0x0, en_lista + 0xc}}) + b_({{en_lista + 0x50, en_lista + 0x54}}) + b_({{donde + 0x38, donde + 0x3c}}) + b_({{donde + 0x5c, donde + 0x60}}) + b_({{donde + 0x64, donde + 0x74}}) + b_({{donde + 0x8c, donde + 0xbc}}) - en_su_sitio;
			s[C_SIGUIENTE_PASO] = b_({{sigue + 0x74, sigue + 0x7c}}) + b_({{sigue + 0x28, sigue + 0x38}});
			s[C_SIGUIENTE_LISTA] = b_({{sigue + 0x74, sigue + 0x7c}}) + b_({{sigue + 0x28, sigue + 0x34}, {sigue + 0x3c, sigue + 0x70}});
			const uint32_t a_nodos = b_({{sigue + 0x74, sigue + 0x78}, {sigue + 0x80, sigue + 0x90}});
			s[C_SIGUIENTE_PASO_N] = b_({{sigue + 0xe0, sigue + 0xe8}}) + b_({{sigue + 0x94, sigue + 0xac}});
			s[C_SIGUIENTE_NODO] = a_nodos + b_({{sigue + 0xe0, sigue + 0xe8}}) + b_({{sigue + 0x94, sigue + 0xa8}, {sigue + 0xb0, sigue + 0xdc}});
			s[C_SIGUIENTE_NADA] = a_nodos + b_({{sigue + 0xe0, sigue + 0xe4}, {sigue + 0xec, sigue + 0xec}}) + b_({{siguiente + 0x44, siguiente + 0x48}}) + b_({{mete_nada + 0x0, mete_nada + 0x14}});
			return true;
		}

		// lua_State of this call and its machine's frame, if they are where they should be.
		static inline bool Situa(Maquina& m, uint32_t l, uint32_t pila, Estado& e)
		{
			uint8_t* const marco = Dir(m, pila - MARCO_LLAMA, MARCO_LLAMA + MARCO);
			if (!marco || l >= TOPE || m.ram[l + GANCHOS] != 0 || L32(m.ram + l + CI) - CI_MIDE >= TOPE - CI_MIDE)
				return false;
			e.l = m.ram + l;
			e.marco = marco + MARCO_LLAMA;
			e.sp = pila;
			return true;
		}
	} // namespace guion

	inline constexpr uint32_t GUION_1 = 0x27bdff50u, GUION_2 = 0xffbf0090u, GUION_LAZO_1 = 0x8fa200acu, GUION_LAZO_2 = 0x8c500000u, GUION_VUELVE_1 = 0x8e630008u, GUION_VUELVE_2 = 0x000210c0u;

	inline bool EsGuion(const Codigo& c, uint32_t pc, Datos& d) { return guion::Conoce(c, pc, d); }
	inline bool EsGuionLazo(const Codigo& c, uint32_t pc, Datos& d) { return guion::Conoce(c, pc - 0x98, d); }
	inline bool EsGuionVuelve(const Codigo& c, uint32_t pc, Datos& d)
	{
		Firma x;
		return c.es(pc - 0x1b0 - 0x240, 55, 0x61e44d102fcbc84cull, x) && x.dir[3] == pc - 0x1b0 && guion::Conoce(c, x.dir[4], d) && d.dir[guion::LLAMA_C] == pc - 16;
	}

	// The loop's function, from its start.
	inline uint32_t HazGuion(Maquina& m, const Datos& d)
	{
		using namespace guion;
		Estado e{};
		if (!Situa(m, U(m, a0), U(m, sp) - MARCO, e))
			return 0;
		const uint32_t ci = L32(e.l + CI);
		Funcion_ f;
		if (!f.mira(m.ram, L32(e.l + BASE), L32(m.ram + ci + CI_PC)))
			return 0;
		for (uint32_t r = 0; r < 8; r++)
			std::memcpy(e.marco + 16 * r, m.r[s0 + r], 16);
		std::memcpy(e.marco + 128, m.r[fp], 16);
		Deja<uint64_t>(e.marco + 144, m.r[ra][0]);
		P32(m.ram + ci + CI_DONDE, e.sp + MARCO_PC);
		P32(m.ram + ci + CI_ESTADO, 2);
		e.pc = f.pc;
		e.k = f.k;
		e.cl = f.cl;
		e.ciclos = s_coste[C_ENTRA];
		return Anda(m, d, e);
	}

	// The loop, back from an instruction that the game's code did or from an event.
	inline uint32_t HazGuionLazo(Maquina& m, const Datos& d)
	{
		using namespace guion;
		Estado e{};
		if (!Situa(m, U(m, s4), U(m, sp), e))
			return 0;
		e.pc = L32(e.marco + MARCO_PC);
		e.k = U(m, s1);
		e.cl = U(m, s5);
		return Anda(m, d, e);
	}

	// One of the game's functions comes back to the script that called it: its results, and the loop again.
	inline uint32_t HazGuionVuelve(Maquina& m, const Datos& d)
	{
		using namespace guion;
		Estado e{};
		const uint8_t* const otro = Dir(m, U(m, sp), MARCO_LLAMA);
		if (!otro || L32(otro + 64) != d.dir[VUELVE_VM] || !Situa(m, U(m, s4), U(m, sp) + MARCO_LLAMA, e) || U(m, s3) != U(m, s4))
			return 0;
		const uint32_t ci = L32(e.l + CI), top = L32(e.l + TOP), primero = top - U(m, v0) * 8;
		if (top >= TOPE || primero > top || primero == 0 || L32(m.ram + ci + CI_BASE) - 8 >= TOPE)
			return 0;
		e.pc = L32(e.marco + MARCO_PC);
		e.k = L32(otro + 16);
		e.cl = U(m, s5);
		e.ciclos = s_coste[C_VUELVE_C];
		Recoge(m.ram, e.l, ci, Lee<int32_t>(otro), primero, e.ciclos);
		return Anda(m, d, e);
	}
} // namespace ForjaMano
