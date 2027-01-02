// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// Forja SX2 (600 in the app): "Esperas exactas", the waits that ForjaEsperas.h (407, 535) and PCSX2 leave going round. Most games finish their
// frame early and wait for the next refresh; when that wait isn't one of the known shapes the EE's thread runs it for real until the event:
// in the reports of 2026-12-31 one 16-byte place takes 35 to 60 % of the EE's thread in Mortal Kombat Shaolin Monks (it waits for the GS's
// field, a 64-bit read of its CSR), MX Unleashed or Silent Hill Origins, and the X-Files runs 294 million cycles of 295 a second.
//
// Here nothing is guessed from the shape. At a jump back, one round is done on a copy (Vuelta): every register and every word it writes is
// v + n * d, what it holds after n rounds more. If the round takes v to v + d and leaves d as it is, with the same way through its branches
// for the next `tope` rounds, the state after k of them is known without running them (k <= tope): the wait's own registers as they are, and
// a counter that goes up in each round (a time limit, an idle counter, in a register or in memory) k steps further.
//
// And nothing else changes either: the cycles of a round are measured on the game's own rounds (two equal ones with no event in between), and
// only whole rounds that end before the next event are left out; the last one, the event and the way out are the game's. So the PS2's clock,
// registers and memory are the ones of running it all, to the cycle (herramientas/banco_juego: the same numbers in every frame).
// No PCSX2 headers: tools tests it on the PC.
#pragma once

#include <cstdint>
#include <iterator>

namespace ForjaEsperasExactas
{
	using u8 = uint8_t;
	using u32 = uint32_t;
	using u64 = uint64_t;
	using s64 = int64_t;

	constexpr u32 kMax = 48; // instructions between the start and the jump back, its delay slot included
	constexpr u32 kPasos = 192; // of a round, its calls included
	constexpr s64 kTope = 1 << 20; // rounds
	constexpr u32 kCeldas = 16, kLecturas = 6, kRegs = 12;

	struct Celda
	{
		u64 sitio; // where it is really: the same memory is seen at several addresses
		u32 dir;
		u8 bytes;
		bool escrita; // in this round
		u64 v0, v; // before the round, now
		s64 d0, d;
	};

	struct Vuelta
	{
		u64 v[32], alto[32]; // the registers: low and high 64 bits
		s64 d[32];
		Celda c[kCeldas];
		u32 nc = 0;
		u32 leidos = 0, escritos = 0; // read before written, written
		bool altos = false; // some 128-bit load or store
		s64 tope = kTope; // rounds that go the same way
		u32 camino = 0; // which way, as a number
		u32 nl = 0; // the loads that came from memory (kLecturas + 1: too many)
		struct { u32 dir; u8 bytes; u64 v; } l[kLecturas];
	};

	// What each round added the last time: with it one pass is enough, which checks it all the same.
	struct Pista
	{
		u32 nr = 0, nc = 0;
		bool hay = false;
		struct { u32 r; s64 d; } r[6];
		struct { u32 dir; u32 bytes; s64 d; } c[4];
	};

	// What a jump back is remembered by. The translated code counts `faltan` down and looks when it goes below zero.
	struct Lugar
	{
		int32_t faltan = 0, castigo = 0;
		u32 inicio = 0, salto = 0;
		u32 n = 0;
		int32_t cortas = 0; // looks with the event just ahead, one after the other
		u32 cuenta = 0; // 707 in the app: looks to let go with the VU1's thread at work: its rounds change something, or look at the hardware
		bool aparatos = false; // `mascara`'s round looks at the hardware
		// the cycles of a round that goes by `camino`, while no block is made again (`codigo`); the arrival it is measured from
		u64 ciclos = 0, codigo = 0, desde = 0, eventos = 0, codigo_desde = 0, huella_desde = 0;
		u32 camino = 0, camino_desde = 0;
		// the last round that changed nothing (its way, `camino`): if it reads the same, it changes nothing again
		u32 mascara = 0, nl = 0;
		u64 regs[kRegs] = {};
		struct { u32 dir; u8 bytes; u64 v; } l[kLecturas] = {};
		Pista pista;
	};

	inline u32 Destino(u32 pc, u32 c) { return pc + 4 + static_cast<u32>(static_cast<int32_t>(static_cast<int16_t>(c & 0xffff)) * 4); }

	enum class Tipo : u8 { No, Normal, Carga, Guarda, Rama, Probable, Salto, Llamada };
	struct Ins
	{
		Tipo tipo = Tipo::No;
		u32 lee = 0, escribe = 0;
	};

	inline Ins Mira(u32 c)
	{
		const u32 op = c >> 26, rs = (c >> 21) & 31, rt = (c >> 16) & 31, rd = (c >> 11) & 31, fn = c & 63;
		const auto b = [](u32 r) { return r ? 1u << r : 0u; };
		if (c == 0xffffffffu) // not in memory
			return {};
		switch (op)
		{
			case 0x00:
				switch (fn)
				{
					case 0x00: case 0x02: case 0x03: case 0x38: case 0x3a: case 0x3b: case 0x3c: case 0x3e: case 0x3f:
						return {Tipo::Normal, b(rt), b(rd)};
					case 0x04: case 0x06: case 0x07: case 0x14: case 0x16: case 0x17:
					case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b: case 0x2d: case 0x2f:
						return {Tipo::Normal, b(rs) | b(rt), b(rd)};
					case 0x0a: case 0x0b: // MOVZ MOVN
						return {Tipo::Normal, b(rs) | b(rt) | b(rd), b(rd)};
					case 0x0f: // SYNC
						return {Tipo::Normal, 0, 0};
					case 0x08: // JR
						return {Tipo::Salto, b(rs), 0};
					case 0x09: // JALR
						return {rd == 31 ? Tipo::Llamada : Tipo::No, b(rs), b(31)};
					default:
						return {};
				}
			case 0x01:
				return rt < 2 ? Ins{Tipo::Rama, b(rs), 0} : rt < 4 ? Ins{Tipo::Probable, b(rs), 0} : Ins{};
			case 0x02:
				return {Tipo::Salto, 0, 0};
			case 0x03:
				return {Tipo::Llamada, 0, b(31)};
			case 0x04: case 0x05:
				return {Tipo::Rama, b(rs) | b(rt), 0};
			case 0x06: case 0x07:
				return rt == 0 ? Ins{Tipo::Rama, b(rs), 0} : Ins{};
			case 0x14: case 0x15:
				return {Tipo::Probable, b(rs) | b(rt), 0};
			case 0x16: case 0x17:
				return rt == 0 ? Ins{Tipo::Probable, b(rs), 0} : Ins{};
			case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x19:
				return {Tipo::Normal, b(rs), b(rt)};
			case 0x0f:
				return {Tipo::Normal, 0, b(rt)};
			case 0x33: // PREF
				return {Tipo::Normal, 0, 0};
			case 0x1e: case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x27: case 0x37: // LQ LB LH LW LBU LHU LWU LD
				return {Tipo::Carga, b(rs), b(rt)};
			case 0x1f: case 0x28: case 0x29: case 0x2b: case 0x3f: // SQ SB SH SW SD
				return {Tipo::Guarda, b(rs) | b(rt), 0};
			default:
				return {};
		}
	}

	// When the jump back is translated: can it be a wait? Only to leave the counting out of the loops that surely aren't; Vuelta is what says so.
	// Every instruction of the known ones, jumps only forward, out or to the start; no load or store that walks along memory; and, without a call,
	// some branch that looks at what a load from a fixed place brought.
	template <class Lee>
	inline bool Puede(u32 inicio, u32 salto, Lee&& lee)
	{
		if (salto < inicio || ((inicio | salto) & 3) || (salto - inicio) / 4 + 2 > kMax)
			return false;
		const u32 n = (salto - inicio) / 4 + 2;
		u32 c[kMax];
		Ins ins[kMax];
		u32 escritos = 0, andan = 0; // written in the loop; written from themselves (r = r + something)
		bool llamada = false, carga = false;
		for (u32 i = 0; i < n; i++)
		{
			c[i] = lee(inicio + i * 4);
			ins[i] = Mira(c[i]);
			if (ins[i].tipo == Tipo::No)
				return false;
			escritos |= ins[i].escribe;
			llamada |= ins[i].tipo == Tipo::Llamada;
			carga |= ins[i].tipo == Tipo::Carga;
			const u32 op = c[i] >> 26, fn = c[i] & 63;
			if ((op == 0x09 || op == 0x19 || (op == 0 && (fn == 0x21 || fn == 0x23 || fn == 0x2d || fn == 0x2f))) && (ins[i].lee & ins[i].escribe))
				andan |= ins[i].escribe;
			if (ins[i].tipo == Tipo::Rama || ins[i].tipo == Tipo::Probable)
			{
				const u32 d = Destino(inicio + i * 4, c[i]);
				if (d > inicio && d <= inicio + i * 4)
					return false; // another loop inside
			}
			else if (ins[i].tipo == Tipo::Salto && op == 0)
				return false; // a jump by a register
		}
		if (!carga && !llamada)
			return false;
		for (u32 i = 0; i < n; i++)
			if ((ins[i].tipo == Tipo::Carga || ins[i].tipo == Tipo::Guarda) && (andan & (1u << ((c[i] >> 21) & 31))))
				return false; // along an array
		if (llamada)
			return true;
		u32 fijo = 0; // what comes from a load of a place that doesn't move
		for (int vez = 0; vez < 3; vez++)
			for (u32 i = 0; i < n; i++)
			{
				if (ins[i].tipo == Tipo::Carga)
				{
					const u32 base = ins[i].lee;
					if (!(base & escritos) || (base & fijo))
						fijo |= ins[i].escribe;
					else // a base made in the loop from a LUI
						for (u32 k = 0; k < i; k++)
							if ((c[k] >> 26) == 0x0f && ins[k].escribe == base)
								fijo |= ins[i].escribe;
				}
				else if (ins[i].tipo == Tipo::Normal && (ins[i].lee & fijo))
					fijo |= ins[i].escribe;
			}
		for (u32 i = 0; i < n; i++)
			if ((ins[i].tipo == Tipo::Rama || ins[i].tipo == Tipo::Probable) && (ins[i].lee & fijo))
				return true;
		return false;
	}

	// n rounds more keep v + n * d between a and b.
	inline void Limite(Vuelta& t, s64 v, s64 d, s64 a, s64 b)
	{
		if (v < a || v > b)
			t.tope = 0;
		else if (d > 0)
			t.tope = (b - v) / d + 1 < t.tope ? (b - v) / d + 1 : t.tope;
		else if (d < 0)
			t.tope = (v - a) / -d + 1 < t.tope ? (v - a) / -d + 1 : t.tope;
	}
	inline bool Cabe(u64 v, s64 d) { return static_cast<s64>(v) > -(1ll << 61) && static_cast<s64>(v) < (1ll << 61) && d > -(1ll << 32) && d < (1ll << 32); }

	// v + n * d < 0, == 0: the answer now, and for how many rounds it stays.
	inline bool Negativo(Vuelta& t, s64 v, s64 d)
	{
		s64 n = kTope;
		if (v < 0 && d > 0)
			n = (-v + d - 1) / d;
		else if (v >= 0 && d < 0)
			n = v / -d + 1;
		t.tope = n < t.tope ? n : t.tope;
		return v < 0;
	}
	inline bool Cero(Vuelta& t, s64 v, s64 d)
	{
		if (d != 0)
		{
			if (v == 0)
				t.tope = 1 < t.tope ? 1 : t.tope;
			else if ((-v) % d == 0 && (-v) / d > 0)
				t.tope = (-v) / d < t.tope ? (-v) / d : t.tope;
		}
		return v == 0;
	}

	// One round from the start with the registers of `t`, back to the start by the jump at `salto`. `lee(pc)`; `carga(dir, bytes, v)`: false if
	// that place can change without an event; `ram(dir)`: where it is, if it is memory and a store there does nothing else, or 0.
	template <class Lee, class Carga, class Ram>
	inline bool Anda(u32 inicio, u32 salto, u32 n, Vuelta& t, Lee&& lee, Carga&& carga, Ram&& ram)
	{
		const u32 fin = inicio + n * 4;
		const auto sx = [](u64 x) { return static_cast<u64>(static_cast<s64>(static_cast<int32_t>(static_cast<u32>(x)))); };
		const auto pon = [&](u32 r, u64 v, s64 d) {
			if (r)
			{
				t.v[r] = v;
				t.d[r] = d;
				t.escritos |= 1u << r;
			}
		};
		// a 32-bit result that moves: it and what it is made of stay in 32 bits
		const auto pon32 = [&](u32 r, s64 v, s64 d) {
			Limite(t, v, d, -0x80000000ll, 0x7fffffffll);
			pon(r, static_cast<u64>(v), d);
		};
		const auto en32 = [&](u32 r) { Limite(t, static_cast<s64>(t.v[r]), t.d[r], -0x80000000ll, 0x7fffffffll); };
		const auto leer = [&](u32 dir, u32 bytes, u64& v, s64& d) {
			const u64 sitio = t.nc ? ram(dir) : 0;
			for (u32 i = 0; i < t.nc; i++)
				if (sitio && sitio < t.c[i].sitio + t.c[i].bytes && t.c[i].sitio < sitio + bytes)
				{
					if (sitio != t.c[i].sitio || bytes != t.c[i].bytes)
						return false;
					v = t.c[i].escrita ? t.c[i].v : t.c[i].v0;
					d = t.c[i].escrita ? t.c[i].d : t.c[i].d0;
					return true;
				}
			d = 0;
			if (!carga(dir, bytes, v))
				return false;
			if (t.nl < kLecturas)
				t.l[t.nl] = {dir, static_cast<u8>(bytes), v};
			t.nl += t.nl <= kLecturas;
			return true;
		};
		const auto guardar = [&](u32 dir, u32 bytes, u64 v, s64 d) {
			if (bytes < 8)
			{
				if (d != 0)
				{
					if (bytes != 4)
						return false;
					Limite(t, static_cast<s64>(v), d, -0x80000000ll, 0x7fffffffll);
				}
				v &= (1ull << (bytes * 8)) - 1;
			}
			const u64 sitio = ram(dir);
			for (u32 i = 0; i < t.nc; i++)
				if (sitio && sitio < t.c[i].sitio + t.c[i].bytes && t.c[i].sitio < sitio + bytes)
				{
					if (sitio != t.c[i].sitio || bytes != t.c[i].bytes)
						return false;
					t.c[i].v = v;
					t.c[i].d = d;
					t.c[i].escrita = true;
					return true;
				}
			u64 antes = 0;
			if (t.nc >= kCeldas || !sitio || !carga(dir, bytes, antes))
				return false;
			t.c[t.nc++] = {sitio, dir, static_cast<u8>(bytes), true, antes, v, 0, d};
			return true;
		};
		const auto haz = [&](u32 c, const Ins& in) {
			const u32 op = c >> 26, rs = (c >> 21) & 31, rt = (c >> 16) & 31, rd = (c >> 11) & 31, sa = (c >> 6) & 31, fn = c & 63;
			const s64 imm = static_cast<int16_t>(c & 0xffff);
			t.leidos |= in.lee & ~t.escritos;
			const u64 a = t.v[rs], b = t.v[rt];
			const s64 da = t.d[rs], db = t.d[rt];
			switch (op)
			{
				case 0x00:
				{
					const bool quietos = !(in.lee & (1u << rs) ? da : 0) && !(in.lee & (1u << rt) ? db : 0);
					if (!quietos)
					{
						if (!Cabe(a, da) || !Cabe(b, db))
							return false;
						const s64 ia = static_cast<s64>(a), ib = static_cast<s64>(b);
						switch (fn)
						{
							case 0x00: // SLL
								if (sa > 24)
									return false;
								en32(rt);
								pon32(rd, ib << sa, db * (1ll << sa));
								return true;
							case 0x21: en32(rs); en32(rt); pon32(rd, ia + ib, da + db); return true;
							case 0x23: en32(rs); en32(rt); pon32(rd, ia - ib, da - db); return true;
							case 0x2d: pon(rd, a + b, da + db); return true;
							case 0x2f: pon(rd, a - b, da - db); return true;
							case 0x25: // OR: a move
								if (a == 0 && da == 0)
									pon(rd, b, db);
								else if (b == 0 && db == 0)
									pon(rd, a, da);
								else
									return false;
								return true;
							case 0x2b: // SLTU, both on the positive side
								Limite(t, ia, da, 0, 1ll << 61);
								Limite(t, ib, db, 0, 1ll << 61);
								[[fallthrough]];
							case 0x2a: pon(rd, Negativo(t, ia - ib, da - db), 0); return true;
							case 0x0a: case 0x0b: // MOVZ MOVN by something that stays
								if (db != 0)
									return false;
								if ((b == 0) == (fn == 0x0a))
									pon(rd, a, da);
								else
									pon(rd, t.v[rd], t.d[rd]);
								return true;
							default: return false;
						}
					}
					u64 v = 0;
					switch (fn)
					{
						case 0x00: v = sx(b << sa); break;
						case 0x02: v = sx(static_cast<u32>(b) >> sa); break;
						case 0x03: v = sx(static_cast<u64>(static_cast<int32_t>(b) >> sa)); break;
						case 0x04: v = sx(b << (a & 31)); break;
						case 0x06: v = sx(static_cast<u32>(b) >> (a & 31)); break;
						case 0x07: v = sx(static_cast<u64>(static_cast<int32_t>(b) >> (a & 31))); break;
						case 0x14: v = b << (a & 63); break;
						case 0x16: v = b >> (a & 63); break;
						case 0x17: v = static_cast<u64>(static_cast<s64>(b) >> (a & 63)); break;
						case 0x38: v = b << sa; break;
						case 0x3a: v = b >> sa; break;
						case 0x3b: v = static_cast<u64>(static_cast<s64>(b) >> sa); break;
						case 0x3c: v = b << (sa + 32); break;
						case 0x3e: v = b >> (sa + 32); break;
						case 0x3f: v = static_cast<u64>(static_cast<s64>(b) >> (sa + 32)); break;
						case 0x21: v = sx(a + b); break;
						case 0x23: v = sx(a - b); break;
						case 0x24: v = a & b; break;
						case 0x25: v = a | b; break;
						case 0x26: v = a ^ b; break;
						case 0x27: v = ~(a | b); break;
						case 0x2a: v = static_cast<s64>(a) < static_cast<s64>(b); break;
						case 0x2b: v = a < b; break;
						case 0x2d: v = a + b; break;
						case 0x2f: v = a - b; break;
						case 0x0a: case 0x0b:
							if ((b == 0) == (fn == 0x0a))
								v = a;
							else
							{
								pon(rd, t.v[rd], t.d[rd]);
								return true;
							}
							break;
						default: return true; // SYNC
					}
					pon(rd, v, 0);
					return true;
				}
				case 0x09:
					if (da == 0)
						pon(rt, sx(a + static_cast<u64>(imm)), 0);
					else
					{
						if (!Cabe(a, da))
							return false;
						en32(rs);
						pon32(rt, static_cast<s64>(a) + imm, da);
					}
					return true;
				case 0x19:
					if (da != 0 && !Cabe(a, da))
						return false;
					pon(rt, a + static_cast<u64>(imm), da);
					return true;
				case 0x0a: case 0x0b:
					if (da == 0)
						pon(rt, op == 0x0a ? static_cast<s64>(a) < imm : a < static_cast<u64>(imm), 0);
					else
					{
						if (!Cabe(a, da))
							return false;
						if (op == 0x0b)
						{
							Limite(t, static_cast<s64>(a), da, 0, 1ll << 61);
							if (imm < 0)
							{
								pon(rt, 1, 0);
								return true;
							}
						}
						pon(rt, Negativo(t, static_cast<s64>(a) - imm, da), 0);
					}
					return true;
				case 0x0c: case 0x0d: case 0x0e:
					if (da != 0)
						return false;
					pon(rt, op == 0x0c ? a & (c & 0xffff) : op == 0x0d ? a | (c & 0xffff) : a ^ (c & 0xffff), 0);
					return true;
				case 0x0f:
					pon(rt, sx(static_cast<u64>(c & 0xffff) << 16), 0);
					return true;
				case 0x33:
					return true;
				default:
					break;
			}
			// loads and stores
			if (da != 0)
				return false;
			const u32 dir0 = static_cast<u32>(a) + static_cast<u32>(imm);
			if (op == 0x1e || op == 0x1f)
			{
				const u32 dir = dir0 & ~15u;
				t.altos = true;
				if (op == 0x1f)
					return guardar(dir, 8, b, db) && guardar(dir + 8, 8, t.alto[rt], 0);
				u64 v, h;
				s64 d, dh;
				if (!leer(dir, 8, v, d) || !leer(dir + 8, 8, h, dh) || dh != 0)
					return false;
				pon(rt, v, d);
				if (rt)
					t.alto[rt] = h;
				return true;
			}
			const u32 bytes = (op & 0x37) == 0x37 ? 8 : (op & 3) == 3 ? 4 : (op & 3) == 1 ? 2 : 1;
			if (dir0 & (bytes - 1))
				return false;
			if (in.tipo == Tipo::Guarda)
				return guardar(dir0, bytes, b, db);
			u64 v;
			s64 d;
			if (!leer(dir0, bytes, v, d))
				return false;
			switch (op)
			{
				case 0x20: v = static_cast<u64>(static_cast<s64>(static_cast<int8_t>(v))); break;
				case 0x21: v = static_cast<u64>(static_cast<s64>(static_cast<int16_t>(v))); break;
				case 0x23: v = sx(v); break;
				default: break;
			}
			if (d != 0)
			{
				if (op == 0x23)
					Limite(t, static_cast<s64>(v), d, -0x80000000ll, 0x7fffffffll);
				else if (op != 0x37)
					return false;
			}
			pon(rt, v, d);
			return true;
		};

		u32 pc = inicio, dentro = 0, vuelve[4];
		for (u32 pasos = 0; pasos < kPasos; pasos++)
		{
			if (!dentro && (pc < inicio || pc >= fin))
				return false; // out: the wait is over
			const u32 c = lee(pc);
			const Ins in = Mira(c);
			const u32 op = c >> 26, rs = (c >> 21) & 31, rt = (c >> 16) & 31;
			if (in.tipo == Tipo::No)
				return false;
			if (in.tipo <= Tipo::Guarda)
			{
				if (!haz(c, in))
					return false;
				pc += 4;
				continue;
			}
			t.leidos |= in.lee & ~t.escritos;
			bool salta = true;
			u32 d = 0;
			if (in.tipo == Tipo::Rama || in.tipo == Tipo::Probable)
			{
				const bool dos = op == 4 || op == 5 || op == 0x14 || op == 0x15;
				const s64 da = t.d[rs], db = dos ? t.d[rt] : 0;
				const u64 a = t.v[rs], b = dos ? t.v[rt] : 0;
				if (dos && da == db)
					salta = a == b;
				else
				{
					if ((da != 0 || db != 0) && (!Cabe(a, da) || !Cabe(b, db)))
						return false;
					const s64 v = static_cast<s64>(a), dif = static_cast<s64>(a - b);
					switch (op)
					{
						case 0x01: salta = Negativo(t, v, da); break;
						case 0x06: case 0x16: case 0x07: case 0x17: salta = v == -0x7fffffffffffffffll - 1 || Negativo(t, v - 1, da); break;
						default: salta = Cero(t, dif, da - db); break;
					}
				}
				if ((op == 0x01 && (rt & 1)) || op == 0x05 || op == 0x15 || op == 0x07 || op == 0x17)
					salta = !salta;
				d = Destino(pc, c);
				t.camino = (t.camino ^ (pc + salta)) * 0x9e3779b1u;
			}
			else if (in.tipo == Tipo::Llamada)
			{
				if (op == 0 && t.d[rs] != 0)
					return false;
				d = op == 3 ? ((pc + 4) & 0xf0000000u) | ((c & 0x03ffffffu) << 2) : static_cast<u32>(t.v[rs]);
				if (dentro >= 4)
					return false;
				vuelve[dentro++] = pc + 8;
				pon(31, pc + 8, 0);
				t.camino = (t.camino ^ d) * 0x9e3779b1u;
			}
			else if (op == 2)
				d = ((pc + 4) & 0xf0000000u) | ((c & 0x03ffffffu) << 2);
			else
			{
				d = static_cast<u32>(t.v[rs]);
				if (!dentro || rs != 31 || t.d[31] != 0 || d != vuelve[dentro - 1])
					return false;
				dentro--;
			}
			if (d & 3)
				return false;
			if (salta || in.tipo != Tipo::Probable)
			{
				const u32 h = lee(pc + 4);
				const Ins m = Mira(h);
				if (m.tipo == Tipo::No || m.tipo > Tipo::Guarda || !haz(h, m))
					return false;
			}
			if (!dentro && salta && d == inicio && in.tipo != Tipo::Llamada)
				return pc == salto; // by another jump back: not the round of this one
			pc = salta ? d : pc + 8;
		}
		return false;
	}

	// From the registers `r` (low and high halves): true if the next t.tope rounds are known; t.d, and t.c with their d, what each adds.
	template <class Lee, class Carga, class Ram>
	inline bool Verifica(u32 inicio, u32 salto, u32 n, const u64* bajo, const u64* alto, Vuelta& t, Pista& pista, Lee&& lee, Carga&& carga, Ram&& ram)
	{
		const auto empieza = [&](Vuelta& x) {
			for (u32 i = 0; i < 32; i++)
			{
				x.v[i] = i ? bajo[i] : 0;
				x.alto[i] = i ? alto[i] : 0;
				x.d[i] = 0;
			}
			x.nc = x.leidos = x.escritos = x.camino = x.nl = 0;
			x.altos = false;
			x.tope = kTope;
		};
		const auto Suma = [](s64 a, s64 b) { return static_cast<s64>(static_cast<u64>(a) + static_cast<u64>(b)); };
		const auto extiende = [](const Celda& c, u64 v) { return c.bytes == 4 ? static_cast<s64>(static_cast<int32_t>(v)) : static_cast<s64>(v); };
		s64 d[32] = {};
		Celda c[kCeldas];
		u32 nc = 0;
		// One round with d and c as what each adds: right if that is what it adds.
		const auto comprueba = [&]() {
			empieza(t);
			for (u32 i = 1; i < 32; i++)
				t.d[i] = d[i];
			for (u32 i = 0; i < nc; i++)
				t.c[i] = c[i];
			t.nc = nc;
			if (!Anda(inicio, salto, n, t, lee, carga, ram) || t.nc != nc || t.tope <= 0)
				return false;
			for (u32 i = 1; i < 32; i++)
				if (t.v[i] != bajo[i] + static_cast<u64>(d[i]) || t.d[i] != d[i] || t.alto[i] != alto[i])
					return false;
			for (u32 i = 0; i < nc; i++)
				if (!t.c[i].escrita || t.c[i].d != c[i].d0 || extiende(t.c[i], t.c[i].v) != Suma(extiende(t.c[i], t.c[i].v0), c[i].d0))
					return false;
			return true;
		};
		if (pista.hay)
		{
			for (u32 i = 0; i < pista.nr; i++)
				d[pista.r[i].r] = pista.r[i].d;
			bool bien = true;
			for (; bien && nc < pista.nc; nc++)
			{
				c[nc] = {ram(pista.c[nc].dir), pista.c[nc].dir, static_cast<u8>(pista.c[nc].bytes), false, 0, 0, pista.c[nc].d, 0};
				bien = c[nc].sitio && carga(c[nc].dir, c[nc].bytes, c[nc].v0);
			}
			if (bien && comprueba())
				return true;
			pista.hay = false;
			for (s64& x : d)
				x = 0;
		}
		empieza(t);
		if (!Anda(inicio, salto, n, t, lee, carga, ram))
			return false;
		bool quieta = true;
		for (u32 i = 1; i < 32; i++)
			if (t.escritos & (1u << i))
			{
				if (t.alto[i] != alto[i])
					return false;
				d[i] = static_cast<s64>(t.v[i] - bajo[i]);
				quieta &= d[i] == 0;
			}
		nc = t.nc;
		for (u32 i = 0; i < nc; i++)
		{
			c[i] = t.c[i];
			c[i].d0 = static_cast<s64>(static_cast<u64>(extiende(c[i], c[i].v)) - static_cast<u64>(extiende(c[i], c[i].v0))); // it may wrap
			c[i].escrita = false;
			if (c[i].d0 != 0 && c[i].bytes < 4)
				return false;
			quieta &= c[i].d0 == 0;
		}
		if (quieta)
			return true;
		// Something moves: the same round again with that as what each round adds.
		if (!comprueba())
			return false;
		pista.nr = pista.nc = 0;
		pista.hay = nc <= std::size(pista.c);
		for (u32 i = 1; pista.hay && i < 32; i++)
			if (d[i] != 0)
			{
				if (pista.nr == std::size(pista.r))
					pista.hay = false;
				else
					pista.r[pista.nr++] = {i, d[i]};
			}
		for (u32 i = 0; pista.hay && i < nc; i++)
			pista.c[pista.nc++] = {c[i].dir, c[i].bytes, c[i].d0};
		return true;
	}

	// What one round leaves (despues) or what there is now, as a number: the round that is measured has to be the one that was known, and no other.
	inline u64 Huella(const Vuelta& t, const u64* bajo, bool despues)
	{
		u64 h = 0x9e3779b97f4a7c15ull;
		const auto mete = [&h](u64 v) { h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 32; };
		for (u32 i = 1; i < 32; i++)
			mete(bajo[i] + (despues ? static_cast<u64>(t.d[i]) : 0));
		for (u32 i = 0; i < t.nc; i++)
		{
			const u64 v = t.c[i].v0 + (despues ? static_cast<u64>(t.c[i].d0) : 0);
			mete(t.c[i].dir);
			mete(t.c[i].bytes < 8 ? v & ((1ull << (t.c[i].bytes * 8)) - 1) : v);
		}
		return h;
	}
} // namespace ForjaEsperasExactas
