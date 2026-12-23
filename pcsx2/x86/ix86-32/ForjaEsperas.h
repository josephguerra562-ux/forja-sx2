// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// Forja SX2 (407 in the app): "Esperas sin vueltas" for every game. A game that waits for the GS, the VU1, the disc or a vsync often goes
// round a loop of a few blocks that only reads memory until an interrupt changes it. PCSX2 skips such loops when they are one block; the
// 147 skipped one of GTA San Andreas by its address in the profile, until the long blocks of the 216 hid it (37 % of the EE's time in the
// 406). Here the loop is found when it is translated, in any game:
//  - Analiza: from the jump back at `salto` to `inicio`, at most kMax instructions, only loads, arithmetic and branches (no store, no
//    COP0/1/2, no lq: the FIFOs), every register it writes written again before each read on every path (so a round is a function of the
//    memory and of registers the loop leaves alone, and the second round does what the first did while the memory is the same), and a
//    way back to `inicio` without a call.
//  - Repite: before time goes on to the next event, one round more is done here, on a copy of the registers: every load from RAM (or a
//    register of the DMAC, the GIF or the VIFs: not a timer), back to `inicio` without a call, the registers as they are. If not, the
//    game does its rounds as on the console.
// No PCSX2 headers: tools/esperas/prueba.cpp tests it on the PC.
#pragma once

#include <cstdint>

namespace ForjaEsperas
{
	constexpr uint32_t kMax = 48; // instructions, the delay slot of the jump back included

	enum class Tipo : uint8_t { No, Normal, Carga, Rama, RamaProbable, Llamada };

	struct Ins
	{
		Tipo tipo = Tipo::No;
		uint32_t lee = 0, escribe = 0; // GPRs, a bit each (never the 0)
	};

	inline Ins Mira(uint32_t c)
	{
		const uint32_t op = c >> 26, rs = (c >> 21) & 31, rt = (c >> 16) & 31, rd = (c >> 11) & 31, fn = c & 63;
		const auto b = [](uint32_t r) { return r ? 1u << r : 0u; };
		Ins i;
		const auto da = [&i](Tipo t, uint32_t lee, uint32_t escribe) { i.tipo = t; i.lee = lee; i.escribe = escribe; return i; };
		switch (op)
		{
			case 0x00:
				switch (fn)
				{
					case 0x00: case 0x02: case 0x03: // SLL SRL SRA
					case 0x38: case 0x3a: case 0x3b: case 0x3c: case 0x3e: case 0x3f: // DSLL DSRL DSRA DSLL32 DSRL32 DSRA32
						return da(Tipo::Normal, b(rt), b(rd));
					case 0x04: case 0x06: case 0x07: case 0x14: case 0x16: case 0x17: // the ones by a register
					case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2a: case 0x2b: case 0x2d: case 0x2f:
						return da(Tipo::Normal, b(rs) | b(rt), b(rd)); // ADDU SUBU AND OR XOR NOR SLT SLTU DADDU DSUBU
					case 0x0f: // SYNC
						return da(Tipo::Normal, 0, 0);
					case 0x09: // JALR: a round that gets here is not a wait (Repite)
						return da(Tipo::Llamada, b(rs), 0);
					default:
						return i;
				}
			case 0x01: // BLTZ BGEZ BLTZL BGEZL
				return rt < 2 ? da(Tipo::Rama, b(rs), 0) : rt < 4 ? da(Tipo::RamaProbable, b(rs), 0) : i;
			case 0x03: // JAL
				return da(Tipo::Llamada, 0, 0);
			case 0x04: case 0x05: // BEQ BNE
				return da(Tipo::Rama, b(rs) | b(rt), 0);
			case 0x06: case 0x07: // BLEZ BGTZ
				return rt == 0 ? da(Tipo::Rama, b(rs), 0) : i;
			case 0x14: case 0x15:
				return da(Tipo::RamaProbable, b(rs) | b(rt), 0);
			case 0x16: case 0x17:
				return rt == 0 ? da(Tipo::RamaProbable, b(rs), 0) : i;
			case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x19: // ADDIU SLTI SLTIU ANDI ORI XORI DADDIU
				return da(Tipo::Normal, b(rs), b(rt));
			case 0x0f: // LUI
				return da(Tipo::Normal, 0, b(rt));
			case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x27: case 0x37: // LB LH LW LBU LHU LWU LD
				return da(Tipo::Carga, b(rs), b(rt));
			default:
				return i;
		}
	}

	inline uint32_t Destino(uint32_t pc, uint32_t c) { return pc + 4 + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(c & 0xffff)) * 4); }

	struct Bucle
	{
		uint32_t inicio = 0, salto = 0; // its first instruction and its jump back
		uint32_t n = 0; // instructions, the last delay slot included
		bool llamada = false; // it has a call some rounds make: Repite before every skip
	};

	// `lee(pc)`: the instruction at pc. The loop has at least one load (a loop without one never ends: not a wait).
	template <class Lee>
	inline bool Analiza(uint32_t inicio, uint32_t salto, Lee&& lee, Bucle& out)
	{
		if (salto < inicio || ((inicio | salto) & 3) || (salto - inicio) / 4 + 2 > kMax)
			return false;
		const uint32_t n = (salto - inicio) / 4 + 2;
		Ins ins[kMax];
		uint32_t destino[kMax] = {}; // of a branch: the index it goes to, n for out of the loop
		bool hueco[kMax] = {}, es_destino[kMax] = {};
		uint32_t escritos = 0;
		bool carga = false, llamada = false;
		for (uint32_t i = 0; i < n; i++)
		{
			const uint32_t pc = inicio + i * 4, c = lee(pc);
			ins[i] = Mira(c);
			const Tipo t = ins[i].tipo;
			if (t == Tipo::No)
				return false;
			const bool salta = t == Tipo::Rama || t == Tipo::RamaProbable || t == Tipo::Llamada;
			if (hueco[i] && salta)
				return false;
			escritos |= ins[i].escribe;
			carga |= t == Tipo::Carga;
			if (!salta)
				continue;
			if (i + 1 >= n)
				return false;
			hueco[i + 1] = true;
			if (t == Tipo::Llamada)
			{
				llamada = true;
				destino[i] = n;
				continue;
			}
			const uint32_t d = Destino(pc, c);
			if (i == n - 2)
			{
				if (d != inicio)
					return false;
				destino[i] = n; // the round ends
			}
			else if (d > pc && d < inicio + n * 4)
			{
				destino[i] = (d - inicio) / 4;
				es_destino[destino[i]] = true;
			}
			else if (d >= inicio && d <= pc)
				return false; // a loop inside the loop
			else
				destino[i] = n;
		}
		if (!carga || (ins[n - 2].tipo != Tipo::Rama && ins[n - 2].tipo != Tipo::RamaProbable))
			return false;
		for (uint32_t i = 0; i < n; i++)
			if (hueco[i] && es_destino[i])
				return false; // a branch into a delay slot
		// What is read before the loop has written it, from the last instruction to the first (every edge goes forward).
		uint32_t viva[kMax + 1] = {};
		for (uint32_t i = n; i-- > 0;)
		{
			uint32_t sale = 0;
			if (hueco[i])
			{
				const uint32_t r = i - 1;
				sale |= viva[destino[r]];
				if (ins[r].tipo == Tipo::Rama && r != n - 2)
					sale |= viva[i + 1];
			}
			else if (ins[i].tipo == Tipo::Rama || ins[i].tipo == Tipo::Llamada)
				sale = viva[i + 1];
			else if (ins[i].tipo == Tipo::RamaProbable)
				sale = viva[i + 1] | (i + 2 <= n ? viva[i + 2] : 0u);
			else
				sale = viva[i + 1];
			viva[i] = ins[i].lee | (sale & ~ins[i].escribe);
		}
		if (viva[0] & escritos)
			return false; // a counter, a list walk: each round is another
		// A way from the first instruction to the jump back with no call: without it no round is a wait, only a loop that calls.
		bool llega[kMax + 1] = {};
		llega[0] = true;
		for (uint32_t i = 0; i < n - 2; i++)
		{
			if (!llega[i] || ins[i].tipo == Tipo::Llamada)
				continue;
			if (ins[i].tipo == Tipo::Rama || ins[i].tipo == Tipo::RamaProbable)
			{
				llega[destino[i]] = true;
				llega[i + 2] = true;
			}
			else
				llega[i + 1] = true;
		}
		if (!llega[n - 2])
			return false;
		out.inicio = inicio;
		out.salto = salto;
		out.n = n;
		out.llamada = llamada;
		return true;
	}

	// The loop `pc` is in, if it is a wait: the first jump back from there on that goes to `pc` or before it (the long blocks stay out of it).
	template <class Lee>
	inline bool Contiene(uint32_t pc, Lee&& lee, Bucle& out)
	{
		for (uint32_t p = pc; p < pc + kMax * 4; p += 4)
		{
			if (((p + 4) & 0xfff) == 0) // the block and its delay slot in one page
				return false;
			const Ins i = Mira(lee(p));
			if (i.tipo == Tipo::No)
				return false;
			if (i.tipo != Tipo::Rama && i.tipo != Tipo::RamaProbable)
				continue;
			const uint32_t d = Destino(p, lee(p));
			if (d <= pc)
				return Analiza(d, p, lee, out);
		}
		return false;
	}

	// One round more from `r` (the 32 GPRs' low 64 bits). `lee` as above; `carga(address, bytes, value)`: false if that address is not memory
	// that waits for an event. True: it came back to `inicio` with the same registers.
	template <class Lee, class Carga>
	inline bool Repite(const Bucle& l, const uint64_t* r, Lee&& lee, Carga&& carga)
	{
		uint64_t g[32];
		for (int i = 0; i < 32; i++)
			g[i] = r[i];
		g[0] = 0;
		uint32_t escritos = 0;
		const auto sx = [](uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); };
		// Without its jump: false if it is a call or a load that can't be.
		const auto haz = [&](uint32_t c) {
			const uint32_t op = c >> 26, rs = (c >> 21) & 31, rt = (c >> 16) & 31, rd = (c >> 11) & 31, sa = (c >> 6) & 31, fn = c & 63;
			const int64_t imm = static_cast<int16_t>(c & 0xffff);
			const uint64_t a = g[rs], b = g[rt];
			uint64_t v = 0;
			uint32_t d = rt;
			switch (op)
			{
				case 0x00:
					d = rd;
					switch (fn)
					{
						case 0x00: v = sx(static_cast<uint32_t>(b) << sa); break;
						case 0x02: v = sx(static_cast<uint32_t>(b) >> sa); break;
						case 0x03: v = sx(static_cast<uint32_t>(static_cast<int32_t>(b) >> sa)); break;
						case 0x04: v = sx(static_cast<uint32_t>(b) << (a & 31)); break;
						case 0x06: v = sx(static_cast<uint32_t>(b) >> (a & 31)); break;
						case 0x07: v = sx(static_cast<uint32_t>(static_cast<int32_t>(b) >> (a & 31))); break;
						case 0x14: v = b << (a & 63); break;
						case 0x16: v = b >> (a & 63); break;
						case 0x17: v = static_cast<uint64_t>(static_cast<int64_t>(b) >> (a & 63)); break;
						case 0x38: v = b << sa; break;
						case 0x3a: v = b >> sa; break;
						case 0x3b: v = static_cast<uint64_t>(static_cast<int64_t>(b) >> sa); break;
						case 0x3c: v = b << (sa + 32); break;
						case 0x3e: v = b >> (sa + 32); break;
						case 0x3f: v = static_cast<uint64_t>(static_cast<int64_t>(b) >> (sa + 32)); break;
						case 0x21: v = sx(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); break;
						case 0x23: v = sx(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); break;
						case 0x24: v = a & b; break;
						case 0x25: v = a | b; break;
						case 0x26: v = a ^ b; break;
						case 0x27: v = ~(a | b); break;
						case 0x2a: v = static_cast<int64_t>(a) < static_cast<int64_t>(b); break;
						case 0x2b: v = a < b; break;
						case 0x2d: v = a + b; break;
						case 0x2f: v = a - b; break;
						case 0x0f: return true;
						default: return false;
					}
					break;
				case 0x09: v = sx(static_cast<uint32_t>(a) + static_cast<uint32_t>(imm)); break;
				case 0x0a: v = static_cast<int64_t>(a) < imm; break;
				case 0x0b: v = a < static_cast<uint64_t>(imm); break;
				case 0x0c: v = a & (c & 0xffff); break;
				case 0x0d: v = a | (c & 0xffff); break;
				case 0x0e: v = a ^ (c & 0xffff); break;
				case 0x0f: v = sx(c << 16); break;
				case 0x19: v = a + static_cast<uint64_t>(imm); break;
				case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x27: case 0x37:
				{
					const uint32_t bytes = op == 0x37 ? 8 : (op & 3) == 3 ? 4 : (op & 3) == 1 ? 2 : 1;
					const uint32_t dir = static_cast<uint32_t>(a) + static_cast<uint32_t>(imm);
					if ((dir & (bytes - 1)) || !carga(dir, bytes, v))
						return false;
					if (op == 0x20)
						v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(v)));
					else if (op == 0x21)
						v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(v)));
					else if (op == 0x23)
						v = sx(static_cast<uint32_t>(v));
					break;
				}
				default:
					return false;
			}
			if (d)
			{
				g[d] = v;
				escritos |= 1u << d;
			}
			return true;
		};
		uint32_t i = 0;
		for (uint32_t pasos = 0; pasos < kMax && i < l.n; pasos++)
		{
			const uint32_t pc = l.inicio + i * 4, c = lee(pc);
			const Ins in = Mira(c);
			if (in.tipo == Tipo::Normal || in.tipo == Tipo::Carga)
			{
				if (!haz(c))
					return false;
				i++;
				continue;
			}
			if (in.tipo != Tipo::Rama && in.tipo != Tipo::RamaProbable)
				return false; // a call, or other code than when it was looked at
			const uint32_t op = c >> 26, rt = (c >> 16) & 31;
			const int64_t a = static_cast<int64_t>(g[(c >> 21) & 31]), b = static_cast<int64_t>(g[rt]);
			bool salta = false;
			switch (op)
			{
				case 0x01: salta = (rt & 1) ? a >= 0 : a < 0; break;
				case 0x04: case 0x14: salta = a == b; break;
				case 0x05: case 0x15: salta = a != b; break;
				case 0x06: case 0x16: salta = a <= 0; break;
				default: salta = a > 0; break;
			}
			if (salta || in.tipo == Tipo::Rama)
			{
				const Ins h = Mira(lee(pc + 4));
				if ((h.tipo != Tipo::Normal && h.tipo != Tipo::Carga) || !haz(lee(pc + 4)))
					return false;
			}
			if (!salta)
			{
				i += 2;
				continue;
			}
			const uint32_t d = Destino(pc, c);
			if (d == l.inicio)
			{
				for (uint32_t k = 1; k < 32; k++)
					if ((escritos & (1u << k)) && g[k] != r[k])
						return false; // something changed since the game's own round
				return true;
			}
			if (d <= pc || d >= l.inicio + l.n * 4)
				return false; // out of the loop: the wait is over
			i = (d - l.inicio) / 4;
		}
		return false;
	}
} // namespace ForjaEsperas
