// SPDX-License-Identifier: GPL-3.0+
// 437 in the app: runs the game's own code and ForjaFunciones.h on the same texts and compares memory and registers.
//   clang++ -O2 -std=c++20 -I pcsx2 tools/funciones/prueba.cpp -o prueba && ./prueba eeMemory.bin <address in hex>
// The memory comes from a save state of yours; nothing of it is kept here.
#include "ForjaFunciones.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static std::vector<uint8_t> M;
struct Regs { uint64_t lo[32]{}, hi[32]{}; };
static uint64_t pasos;

template <class T> static T& En(uint32_t a) { if (a + sizeof(T) > M.size()) { printf("fuera %08x\n", a); exit(2); } return *reinterpret_cast<T*>(&M[a]); }
static uint64_t S32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

static bool Uno(Regs& r, uint32_t w, uint32_t pc, uint32_t& salto, bool& anula)
{
	const uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31, f = w & 63;
	const int32_t im = static_cast<int16_t>(w);
	const uint32_t dir = static_cast<uint32_t>(r.lo[rs]) + im;
	pasos++;
	auto pon = [&](uint32_t d, uint64_t v) { if (d) r.lo[d] = v; };
	auto rama = [&](bool si, bool likely) { if (si) salto = pc + 4 + im * 4; else if (likely) anula = true; };
	switch (op)
	{
		case 0:
			switch (f)
			{
				case 0x00: pon(rd, S32(static_cast<uint32_t>(r.lo[rt]) << sa)); return true;
				case 0x03: pon(rd, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(r.lo[rt]) >> sa))); return true;
				case 0x08: salto = static_cast<uint32_t>(r.lo[rs]); return true;
				case 0x21: pon(rd, S32(static_cast<uint32_t>(r.lo[rs] + r.lo[rt]))); return true;
				case 0x24: pon(rd, r.lo[rs] & r.lo[rt]); return true;
				case 0x25: pon(rd, r.lo[rs] | r.lo[rt]); return true;
				case 0x27: pon(rd, ~(r.lo[rs] | r.lo[rt])); return true;
				case 0x2d: pon(rd, r.lo[rs] + r.lo[rt]); return true;
				case 0x2f: pon(rd, r.lo[rs] - r.lo[rt]); return true;
				case 0x38: pon(rd, r.lo[rt] << sa); return true;
				case 0x3c: pon(rd, r.lo[rt] << (sa + 32)); return true;
				case 0x3e: pon(rd, r.lo[rt] >> (sa + 32)); return true;
			}
			break;
		case 3: r.lo[31] = pc + 8; salto = (pc & 0xf0000000u) | ((w & 0x3ffffffu) << 2); return true;
		case 4: rama(r.lo[rs] == r.lo[rt], false); return true;
		case 5: rama(r.lo[rs] != r.lo[rt], false); return true;
		case 0x14: rama(r.lo[rs] == r.lo[rt], true); return true;
		case 0x15: rama(r.lo[rs] != r.lo[rt], true); return true;
		case 9: pon(rt, S32(static_cast<uint32_t>(r.lo[rs]) + im)); return true;
		case 0xc: pon(rt, r.lo[rs] & (w & 0xffff)); return true;
		case 0xd: pon(rt, r.lo[rs] | (w & 0xffff)); return true;
		case 0xf: pon(rt, S32(w << 16)); return true;
		case 0x20: pon(rt, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(En<uint8_t>(dir))))); return true;
		case 0x24: pon(rt, En<uint8_t>(dir)); return true;
		case 0x28: En<uint8_t>(dir) = static_cast<uint8_t>(r.lo[rt]); return true;
		case 0x37: pon(rt, En<uint64_t>(dir)); return true;
		case 0x3f: En<uint64_t>(dir) = r.lo[rt]; return true;
		case 0x1e: { const uint32_t a = dir & ~15u; if (rt) { r.lo[rt] = En<uint64_t>(a); r.hi[rt] = En<uint64_t>(a + 8); } return true; }
		case 0x1f: { const uint32_t a = dir & ~15u; En<uint64_t>(a) = r.lo[rt]; En<uint64_t>(a + 8) = r.hi[rt]; return true; }
		case 0x1c:
		{
			const uint32_t caso = (f << 8) | sa;
			auto po = [&](uint64_t a, uint64_t b) { if (rd) { r.lo[rd] = a; r.hi[rd] = b; } };
			if (caso == ((0x09u << 8) | 0x0e)) { po(r.lo[rt], r.lo[rs]); return true; } // pcpyld
			if (caso == ((0x29u << 8) | 0x0e)) { po(r.hi[rs], r.hi[rt]); return true; } // pcpyud
			if (caso == ((0x09u << 8) | 0x12)) { po(r.lo[rs] & r.lo[rt], r.hi[rs] & r.hi[rt]); return true; } // pand
			if (caso == ((0x29u << 8) | 0x13)) { po(~(r.lo[rs] | r.lo[rt]), ~(r.hi[rs] | r.hi[rt])); return true; } // pnor
			if (caso == ((0x08u << 8) | 0x09)) // psubb
			{
				auto b = [](uint64_t x, uint64_t y) { uint64_t z = 0; for (int i = 0; i < 64; i += 8) z |= ((((x >> i) & 255) - ((y >> i) & 255)) & 255) << i; return z; };
				po(b(r.lo[rs], r.lo[rt]), b(r.hi[rs], r.hi[rt]));
				return true;
			}
			break;
		}
	}
	printf("instruccion sin hacer %08x en %08x\n", w, pc);
	return false;
}

static bool Corre(Regs& r, uint32_t pc)
{
	const uint32_t fin = static_cast<uint32_t>(r.lo[31]);
	for (int i = 0; i < 200000; i++)
	{
		uint32_t salto = 0; bool anula = false;
		if (!Uno(r, En<uint32_t>(pc), pc, salto, anula))
			return false;
		if (salto)
		{
			uint32_t s2 = 0; bool a2 = false;
			if (!Uno(r, En<uint32_t>(pc + 4), pc + 4, s2, a2))
				return false;
			if (salto == fin)
				return true;
			pc = salto;
		}
		else
			pc += anula ? 8 : 4;
	}
	return false;
}

int main(int argc, char** argv)
{
	if (argc < 3)
		return 1;
	FILE* f = fopen(argv[1], "rb");
	if (!f)
		return 1;
	M.resize(32 << 20);
	const size_t leido = fread(M.data(), 1, M.size(), f);
	fclose(f);
	printf("memoria %zu\n", leido);
	const uint32_t pc = strtoul(argv[2], nullptr, 16);
	ForjaFunciones::Clave c;
	const auto lee = [](uint32_t a, int n) -> const uint32_t* { return a + n * 4 <= M.size() ? &En<uint32_t>(a) : nullptr; };
	const auto cuesta = [](uint32_t) { return 9u; };
	int hallados = 0;
	for (uint32_t a = 0x100000; a < 0x700000; a += 4)
		if (ForjaFunciones::EsClave(a, lee, cuesta, c))
		{
			hallados++;
			printf("hallada en %08x: destino %08x tabla %08x fijo %u letra %u\n", a, c.destino, c.tabla, c.raw_fijo / 9, c.raw_letra / 9);
		}
	if (!ForjaFunciones::EsClave(pc, lee, cuesta, c))
		return printf("no es la funcion\n"), 1;
	std::mt19937 g(437);
	int malos = 0;
	double por_letra = 0; uint64_t letras = 0;
	for (int caso = 0; caso < 300000 && malos < 10; caso++)
	{
		const uint32_t src = 0x1f00000 + (g() % 64), n = g() % 4 ? g() % 24 : g() % 200, pila = 0x1ff0000;
		for (uint32_t i = 0; i < n; i++)
		{
			const int modo = g() % 8;
			M[src + i] = modo < 5 ? "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789"[g() % 63] : static_cast<uint8_t>(1 + g() % 255);
		}
		M[src + n] = 0;
		for (int i = 0; i < 300; i++)
			M[c.destino + i] = static_cast<uint8_t>(g());
		for (int i = 0; i < 64; i++)
			M[pila - 32 + i] = static_cast<uint8_t>(g());
		std::vector<uint8_t> antes(M.begin() + c.destino, M.begin() + c.destino + 300);
		Regs r;
		for (int i = 1; i < 32; i++)
			r.lo[i] = (static_cast<uint64_t>(g()) << 32) | g(), r.hi[i] = (static_cast<uint64_t>(g()) << 32) | g();
		r.lo[4] = src; r.lo[29] = pila; r.lo[31] = 0x123450;
		const Regs r0 = r;
		pasos = 0;
		if (!Corre(r, pc))
			return printf("no corre\n"), 1;
		if (n) por_letra += static_cast<double>(pasos), letras += 1, por_letra -= 0;
		std::vector<uint8_t> juego(M.begin() + c.destino, M.begin() + c.destino + 300);
		memcpy(&M[c.destino], antes.data(), 300);
		ForjaFunciones::ClaveSale s;
		const bool hecho = ForjaFunciones::HazClave(&M[src], &M[c.destino], &M[c.tabla], 256, s);
		bool ok = hecho && s.n == n && !memcmp(&M[c.destino], juego.data(), 300);
		ok = ok && r.lo[2] == (s.clave & 0x7fffffffu); // v0's upper half is what the copy by sixteens leaves there: nobody reads it
		ok = ok && r.lo[4] == S32(c.destino + n) && r.lo[5] == S32(s.clave) && r.lo[29] == r0.lo[29] && r.lo[31] == r0.lo[31];
		ok = ok && r.lo[7] == S32(c.destino) && (n == 0 || r.lo[3] == S32(s.antes));
		for (int i = 16; i < 31; i++)
			ok = ok && r.lo[i] == r0.lo[i] && r.hi[i] == r0.hi[i];
		if (!ok)
			malos++, printf("mal: n %u src %08x v0 %llx/%x v1 %llx/%x memoria %s a0 %llx a1 %llx a3 %llx\n", n, src, (unsigned long long)r.lo[2], s.clave,
				(unsigned long long)r.lo[3], s.antes, memcmp(&M[c.destino], juego.data(), 300) ? "distinta" : "igual", (unsigned long long)r.lo[4],
				(unsigned long long)r.lo[5], (unsigned long long)r.lo[7]);
	}
	printf("%d hallada(s), 300000 casos, %d malos, %.0f instrucciones por llamada\n", hallados, malos, por_letra / letras);
	return malos != 0;
}
