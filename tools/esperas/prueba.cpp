// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 407 in the app: tests ForjaEsperas.h on the PC. 1: random loops against a plain interpreter of its own: whenever Analiza takes one, two
// rounds from any registers over the same memory leave the same registers, and Repite says yes exactly when the round comes back. 2: loops
// written by hand that it must take or leave. 3 (535 in the app): loops that call functions with stores, against the same interpreter, that
// goes into them and writes: Repite may only say yes if that round leaves every register and all the memory as they were. With files (32 MB of the EE's memory each): how many waits it finds there.
//   g++ -O2 -std=c++20 -I pcsx2/x86/ix86-32 tools/esperas/prueba.cpp -o prueba && ./prueba [eeMemory.bin ...]
#include "ForjaEsperas.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using u32 = uint32_t;
using u64 = uint64_t;
using namespace ForjaEsperas;

static std::vector<u32> mem(1 << 16); // 256 KB
static u32 leew(u32 a) { return mem[(a & 0x3ffff) >> 2]; }
static u32 I(u32 op, u32 rs, u32 rt, int imm) { return op << 26 | rs << 21 | rt << 16 | (static_cast<u32>(imm) & 0xffff); }
static u32 R(u32 fn, u32 rs, u32 rt, u32 rd, u32 sa = 0) { return rs << 21 | rt << 16 | rd << 11 | sa << 6 | fn; }

// A plain interpreter, written apart from Repite: runs from pc until it goes to `inicio` (1), leaves the loop (2) or calls (3).
// With `entra` it goes into the calls and does the stores.
static int Corre(const Bucle& l, u64* g, bool entra = false)
{
	u32 pc = l.inicio;
	int hondo = 0;
	int pend = -1; // the branch's outcome after its delay slot
	u32 dest = 0;
	const auto s32x = [](u64 v) { return static_cast<u64>(static_cast<int64_t>(static_cast<int32_t>(static_cast<u32>(v)))); };
	for (int k = 0; k < 400; k++)
	{
		if (!hondo && (pc < l.inicio || pc >= l.inicio + l.n * 4))
			return 2;
		const u32 c = leew(pc), op = c >> 26, rs = c >> 21 & 31, rt = c >> 16 & 31, rd = c >> 11 & 31, sa = c >> 6 & 31, fn = c & 63;
		const int64_t A = static_cast<int64_t>(g[rs]), B = static_cast<int64_t>(g[rt]);
		const int imm = static_cast<int16_t>(c & 0xffff);
		const bool era = pend >= 0;
		bool rama = false, cond = false, prob = false;
		u64 v = 0;
		u32 d = 0;
		if (op == 0)
		{
			d = rd;
			if (fn == 9 && !entra) return 3;
			else if (fn == 9 || fn == 8)
			{
				if (era || (fn == 8 && (rs != 31 || !hondo)) || (fn == 9 && rd != 31)) return -1;
				dest = static_cast<u32>(A);
				if (dest & 3) return -1;
				hondo += fn == 9 ? 1 : -1;
				if (fn == 9) g[31] = pc + 8;
				pend = 2;
				pc += 4;
				continue;
			}
			else if (fn == 0) v = s32x(static_cast<u32>(B) << sa);
			else if (fn == 2) v = s32x(static_cast<u32>(B) >> sa);
			else if (fn == 0x21) v = s32x(static_cast<u64>(A + B));
			else if (fn == 0x23) v = s32x(static_cast<u64>(A - B));
			else if (fn == 0x24) v = static_cast<u64>(A & B);
			else if (fn == 0x25) v = static_cast<u64>(A | B);
			else if (fn == 0x2a) v = A < B;
			else if (fn == 0x2b) v = static_cast<u64>(A) < static_cast<u64>(B);
			else if (fn == 0x2d) v = static_cast<u64>(A) + static_cast<u64>(B);
			else if (fn == 0x3c) v = static_cast<u64>(B) << (32 + sa);
			else if (fn == 0x3e) v = static_cast<u64>(B) >> (32 + sa);
			else return -1;
		}
		else if (op == 3 && !entra) return 3;
		else if (op == 3)
		{
			if (era) return -1;
			dest = (c & 0x3ffffff) << 2;
			hondo++;
			g[31] = pc + 8;
			pend = 2;
			pc += 4;
			continue;
		}
		else if (op == 0x2b || op == 0x3f)
		{
			const u32 a = static_cast<u32>(A + imm);
			if (!entra || (a & (op == 0x3f ? 7 : 3))) return -1;
			mem[(a & 0x3ffff) >> 2] = static_cast<u32>(B);
			if (op == 0x3f) mem[((a + 4) & 0x3ffff) >> 2] = static_cast<u32>(static_cast<u64>(B) >> 32);
			d = 0;
		}
		else if (op == 1) { rama = true; cond = (rt & 1) ? A >= 0 : A < 0; prob = rt >= 2; }
		else if ((op & 0x0f) >= 4 && (op & 0x0f) <= 7 && (op >> 4) < 2)
		{
			rama = true;
			prob = op >= 0x14;
			const u32 q = op & 3;
			cond = q == 0 ? A == B : q == 1 ? A != B : q == 2 ? A <= 0 : A > 0;
		}
		else
		{
			d = rt;
			if (op == 9) v = s32x(static_cast<u64>(A + imm));
			else if (op == 0x0a) v = A < imm;
			else if (op == 0x0c) v = static_cast<u64>(A) & (c & 0xffff);
			else if (op == 0x0d) v = static_cast<u64>(A) | (c & 0xffff);
			else if (op == 0x0f) v = s32x(static_cast<u64>(c & 0xffff) << 16);
			else if (op == 0x23) { if (entra && (static_cast<u32>(A + imm) & 3)) return -1; v = s32x(leew(static_cast<u32>(A + imm))); }
			else if (op == 0x37) { const u32 a = static_cast<u32>(A + imm); if (a & 7) return -1; v = leew(a) | static_cast<u64>(leew(a + 4)) << 32; }
			else if (op == 0x24) v = leew(static_cast<u32>(A + imm)) >> ((static_cast<u32>(A + imm) & 3) * 8) & 0xff;
			else return -1;
		}
		if (d) g[d] = v;
		if (rama)
		{
			if (era) return -1;
			dest = Destino(pc, c);
			pend = cond;
			pc += 4;
			if (prob && !cond) { pend = -1; pc += 4; }
			continue;
		}
		pc += 4;
		if (era)
		{
			if (pend) { pc = dest; if (pc == l.inicio && pend == 1 && !hondo) return 1; }
			pend = -1;
		}
	}
	return -1;
}

static bool carga(u32 a, u32 bytes, u64& v)
{
	const u32 w = leew(a);
	if (bytes == 8) { v = w | static_cast<u64>(leew(a + 4)) << 32; return true; }
	v = bytes == 4 ? w : bytes == 2 ? (w >> ((a & 2) * 8) & 0xffff) : (w >> ((a & 3) * 8) & 0xff);
	return true;
}

static bool guarda(u32 a, u32 bytes, u64 v)
{
	u64 hay = 0;
	carga(a, bytes, hay);
	return hay == v;
}

int main(int argc, char** argv)
{
	std::mt19937 rng(407);
	const auto al = [&](u32 n) { return static_cast<u32>(rng() % n); };
	const u32 base = 0x1000;
	u64 tomados = 0, vueltas = 0, vuelven = 0, mal = 0, si = 0, no = 0;
	for (int caso = 0; caso < 6000000; caso++)
	{
		const u32 n = 3 + al(14);
		const auto reg = [&] { return al(4) == 0 ? 28u + al(2) : 2u + al(5); }; // few registers: they meet often
		bool hueco = false;
		for (u32 i = 0; i < n; i++)
		{
			const u32 pc = base + i * 4;
			u32 c = 0;
			if (i == n - 2)
				c = I(al(4) ? 5 : al(2) ? 4 : 0x15, reg(), al(2) ? 0 : reg(), -static_cast<int>(n - 2) - 1);
			else
			{
				const u32 q = al(hueco || i == n - 1 ? 12 : 16);
				const u32 w = 2 + al(5);
				if (q < 4) c = I(al(3) ? 0x23 : 0x24, reg(), w, static_cast<int>(al(64)) * 4);
				else if (q < 5) c = I(9, al(2) ? 0 : reg(), w, static_cast<int>(al(9)) - 4);
				else if (q < 6) c = I(0x0c, reg(), w, 1 << al(8));
				else if (q < 7) c = I(0x0a, reg(), w, 2);
				else if (q < 8) c = I(0x0f, 0, w, 0x10);
				else if (q < 11) { const u32 f[] = {0x21, 0x23, 0x24, 0x25, 0x2a, 0x2b, 0x2d}; c = R(f[al(7)], reg(), reg(), w); }
				else if (q < 12) c = 0;
				else if (al(12) == 0) c = R(9, reg(), 0, 31);
				else { const u32 o[] = {4, 5, 0x14, 0x15}; c = I(o[al(4)], reg(), al(2) ? 0 : reg(), static_cast<int>(1 + al(n))); }
			}
			const Tipo t = Mira(c).tipo;
			hueco = t == Tipo::Rama || t == Tipo::RamaProbable || t == Tipo::Llamada;
			mem[pc >> 2] = c;
		}
		Bucle l;
		if (!Analiza(base, base + (n - 2) * 4, leew, l))
			continue;
		tomados++;
		for (int rep = 0; rep < 3; rep++)
		{
			for (int k = 0; k < 64; k++)
				mem[(0x8000 >> 2) + k] = al(3) ? al(3) : rng();
			u64 g[32];
			for (u32 k = 0; k < 32; k++)
				g[k] = al(2) ? 0x8000 + al(8) * 4 : al(3);
			g[0] = 0;
			// A load's base may be anything: every address is somewhere in this memory.
			vueltas++;
			if (Corre(l, g) != 1)
				continue;
			vuelven++;
			u64 a[32];
			std::memcpy(a, g, sizeof(a));
			const int r2 = Corre(l, a);
			if (r2 != 1 || std::memcmp(a, g, sizeof(a)) != 0)
			{
				if (!mal++)
					std::printf("MAL: the second round is another (case %d, r2 %d)\n", caso, r2);
			}
			bool alin = true;
			const bool rep_si = Repite(l, g, leew, [&](u32 d, u32 b, u64& v) { return carga(d, b, v); }, guarda);
			(void)alin;
			(rep_si ? si : no)++;
			// Now the memory changes: Repite must say the same as a round of the plain one.
			for (int k = 0; k < 8; k++)
				mem[(0x8000 >> 2) + al(64)] = al(3);
			std::memcpy(a, g, sizeof(a));
			const int r3 = Corre(l, a);
			const bool igual = r3 == 1 && std::memcmp(a, g, sizeof(a)) == 0;
			if (Repite(l, g, leew, [&](u32 d, u32 b, u64& v) { return carga(d, b, v); }, guarda) && !igual)
			{
				if (!mal++)
					std::printf("MAL: Repite says yes and it is not (case %d)\n", caso);
			}
		}
	}
	std::printf("random: %llu loops taken, %llu rounds, %llu came back; Repite yes %llu, no %llu (a load out of line); wrong %llu\n",
		(unsigned long long)tomados, (unsigned long long)vueltas, (unsigned long long)vuelven, (unsigned long long)si, (unsigned long long)no, (unsigned long long)mal);

	// 3: a loop with a call on some way, of a function at 0x4000 that may call another one at 0x5000; what they write is at 0x8000 or the stack.
	u64 con_llamada = 0, dijo_si = 0, era_si = 0, mal3 = 0, distintas = 0;
	for (int caso = 0; caso < 3000000; caso++)
	{
		const auto dato = [&] { return al(4) == 0 ? 29u : 28u; };
		const auto cuerpo = [&](u32 pc, u32 cuantas) {
			for (u32 i = 0; i < cuantas; i++, pc += 4)
			{
				const u32 q = al(10), w = 2 + al(5), v = al(6) == 0 ? 31u : 2 + al(5);
				u32 c = 0;
				if (q < 3) c = I(0x23, dato(), w, static_cast<int>(al(8)) * 4);
				else if (q < 6) c = I(0x2b, dato(), v, static_cast<int>(al(8)) * 4);
				else if (q < 7) c = I(al(2) ? 0x3f : 0x37, dato(), v == 31 ? w : v, static_cast<int>(al(4)) * 8);
				else if (q < 8) { const u32 f[] = {0x21, 0x24, 0x25, 0x2b, 0x2d}; c = R(f[al(5)], 2 + al(5), al(2) ? 0 : 2 + al(5), w); }
				else if (q < 9) c = I(9, al(2) ? 0 : 2 + al(5), w, al(3));
				mem[pc >> 2] = c;
			}
			return pc;
		};
		// lw v1; lw v0; beq v0,0,+3 / addu a0; jalr v0 (or jal) / addu a1; bne / nop
		u32 pc = cuerpo(base, 1 + al(3));
		mem[pc >> 2] = I(0x23, 28, 2, 124); pc += 4;
		mem[pc >> 2] = I(4, 2, 0, 3); pc += 4;
		mem[pc >> 2] = R(0x2d, 28, 0, 4); pc += 4;
		mem[pc >> 2] = al(3) ? R(9, 2, 0, 31) : (3u << 26 | 0x4000 >> 2); pc += 4;
		mem[pc >> 2] = al(2) ? 0 : I(0x2b, 28, 5, 28); pc += 4;
		mem[pc >> 2] = I(al(8) ? 0x23 : 0x0b, 28, 3, 120); pc += 4;
		const u32 salto = pc;
		mem[pc >> 2] = I(al(6) ? 4 : 5, 3, 0, -static_cast<int>((pc - base) / 4) - 1); pc += 4;
		mem[pc >> 2] = 0;
		u32 f = 0x4000;
		const bool pila = al(2), otra = pila && al(2);
		if (pila) { mem[f >> 2] = I(9, 29, 29, -32); f += 4; mem[f >> 2] = I(0x3f, 29, 31, 16); f += 4; }
		f = cuerpo(f, al(6));
		if (otra) { mem[f >> 2] = 3u << 26 | 0x5000 >> 2; f += 4; mem[f >> 2] = 0; f += 4; f = cuerpo(f, al(3)); }
		if (al(3) == 0) { mem[f >> 2] = I(al(2) ? 4 : 0x15, 2 + al(5), 0, 2); f += 4; mem[f >> 2] = 0; f += 4; mem[f >> 2] = I(9, 0, 2 + al(5), 1); f += 4; }
		if (pila) { mem[f >> 2] = I(0x37, 29, 31, 16); f += 4; }
		mem[f >> 2] = R(8, 31, 0, 0); f += 4;
		mem[f >> 2] = pila ? I(9, 29, 29, 32) : al(2) ? 0 : I(0x2b, 28, 2 + al(5), 8);
		f = cuerpo(0x5000, al(4));
		mem[f >> 2] = R(8, 31, 0, 0); mem[(f >> 2) + 1] = 0;
		Bucle l;
		if (!Analiza(base, salto, leew, l))
			continue;
		con_llamada += l.llamada;
		for (int k = 0; k < 64; k++)
			mem[(0x8000 >> 2) + k] = al(3) ? al(3) : rng();
		mem[(0x8000 + 120) >> 2] = 0;
		mem[(0x8000 + 124) >> 2] = al(5) ? 0x4000 : 0;
		u64 g[32];
		for (u32 k = 0; k < 32; k++)
			g[k] = al(3);
		g[0] = 0;
		g[28] = 0x8000;
		g[29] = 0x9000;
		// Some rounds of its own first, as in the game: what it writes settles.
		bool sigue = true;
		for (u32 k = 0; k < 1 + al(3) && sigue; k++)
			sigue = Corre(l, g, true) == 1;
		if (!sigue)
			continue;
		const bool dice = Repite(l, g, leew, [&](u32 d, u32 b, u64& v) { return carga(d, b, v); }, guarda);
		u64 a[32];
		std::memcpy(a, g, sizeof(a));
		const std::vector<u32> antes(mem.begin() + (0x8f00 >> 2), mem.begin() + (0x9100 >> 2)), datos(mem.begin() + (0x8000 >> 2), mem.begin() + (0x8100 >> 2));
		const bool igual = Corre(l, a, true) == 1 && std::memcmp(a, g, sizeof(a)) == 0 && std::equal(antes.begin(), antes.end(), mem.begin() + (0x8f00 >> 2)) &&
			std::equal(datos.begin(), datos.end(), mem.begin() + (0x8000 >> 2));
		dijo_si += dice;
		era_si += igual;
		if (dice && !igual && !mal3++)
			std::printf("MAL: with calls, Repite says yes and the round changes something (case %d)\n", caso);
		distintas += !dice && igual;
	}
	mal += mal3;
	std::printf("with calls: %llu loops, Repite yes %llu, rounds that change nothing %llu (it says no to %llu of them); wrong %llu\n",
		(unsigned long long)con_llamada, (unsigned long long)dijo_si, (unsigned long long)era_si, (unsigned long long)distintas, (unsigned long long)mal3);
	{
		Lugar l;
		u64 miradas = 0;
		for (int k = 0; k < 1000000; k++)
			if (--l.faltan < 0) { miradas++; Descanso(l, false); }
		Lugar b;
		u64 buenas = 0;
		for (int k = 0; k < 1000; k++)
			if (--b.faltan < 0) { buenas++; Descanso(b, true); }
		std::printf("rest: %llu looks in a million rounds that always say no; %llu in 1000 that say yes\n", (unsigned long long)miradas, (unsigned long long)buenas);
		mal += miradas > 1100 || buenas != 1000;
	}

	const auto prueba = [&](const char* que, std::vector<u32> v, bool espera) {
		for (u32 i = 0; i < v.size(); i++)
			mem[(base >> 2) + i] = v[i];
		Bucle l;
		const bool es = Analiza(base, base + static_cast<u32>(v.size() - 2) * 4, leew, l);
		if (es != espera)
			mal++;
		std::printf("%-46s %s%s\n", que, es ? "wait" : "not", es == espera ? "" : "   <-- WRONG");
	};
	prueba("poll a word", {I(0x23, 28, 2, 16), 0, I(4, 2, 0, -3), 0}, true);
	prueba("two exits, a flag", {I(0x23, 28, 2, 16), I(5, 2, 0, 5), 0, I(0x23, 28, 2, 20), I(4, 2, 0, -5), 0}, true);
	prueba("a counter to a limit", {I(0x23, 28, 2, 16), I(9, 3, 3, 1), I(5, 2, 0, 9), I(0x0a, 3, 4, 99), I(5, 4, 0, -5), 0}, false);
	prueba("a list walk", {I(0x23, 4, 4, 0), I(0x23, 4, 2, 4), I(5, 2, 0, -3), 0}, false);
	prueba("a store", {I(0x23, 28, 2, 16), I(0x2b, 28, 2, 20), I(4, 2, 0, -3), 0}, false);
	prueba("no load", {I(9, 0, 2, 1), 0, I(5, 2, 0, -3), 0}, false);
	prueba("a FIFO (lq)", {I(0x1e, 3, 2, 0), 0, I(5, 2, 0, -3), 0}, false);

	for (int f = 1; f < argc; f++)
	{
		std::FILE* h = std::fopen(argv[f], "rb");
		if (!h)
			continue;
		std::vector<u32> m(8 * 1024 * 1024);
		const size_t leidos = std::fread(m.data(), 4, m.size(), h);
		std::fclose(h);
		const auto lee = [&](u32 a) { return (a >> 2) < leidos ? m[a >> 2] : 0xffffffffu; };
		u32 hay = 0, varios = 0, con = 0;
		for (u32 a = 0x100000; a + 8 < leidos * 4; a += 4)
		{
			const Ins i = Mira(lee(a));
			if (i.tipo != Tipo::Rama && i.tipo != Tipo::RamaProbable)
				continue;
			const u32 d = Destino(a, lee(a));
			Bucle l;
			if (d > a || !Analiza(d, a, lee, l))
				continue;
			hay++;
			con += l.llamada;
			bool dentro = false;
			for (u32 p = d; p < a; p += 4)
			{
				const Tipo t = Mira(lee(p)).tipo;
				dentro |= t == Tipo::Rama || t == Tipo::RamaProbable || t == Tipo::Llamada;
			}
			varios += dentro;
			if (dentro && (varios <= 12 || (d >= 0x34de00 && d < 0x34e000)))
				std::printf("   %08x-%08x%s\n", d, a, l.llamada ? " with a call" : "");
		}
		std::printf("%s: %u waits, %u of more than one block, %u with a call\n", argv[f], hay, varios, con);
	}
	return mal ? 1 : 0;
}
