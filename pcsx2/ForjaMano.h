// SPDX-License-Identifier: GPL-3.0+
// 507 in the app, "Funciones a mano" 2 ([Forja] EEFuncionesMano=2): the functions of a game that weigh the most in the EE, written by hand as the
// key of a name was in the 437 (ForjaFunciones.h). Each one is known by the fingerprint of all its code with the addresses left out (Firmar),
// never by where it is or by the game's name. The same rules for all of them:
//  - what the function's caller may see is what the game's code leaves: v0 (and v1 if it returns two), s0-s8, gp, sp, ra, f0, f20-f31 and memory,
//    except below the stack; the registers that a call spoils anyway are left as they were.
//  - anything unusual (an address that isn't plain RAM or the scratchpad) is left to the game's code: 0, with nothing written yet.
//  - the PS2's cycles that the game's code takes are counted (Maquina::ciclos).
// Header only, without the emulator's types: herramientas/banco_ee/funciones.cpp in the lab runs each one against the EE's real recompiler with
// a real memory. Of a game's code there are only the two words each entry point starts with (a quick look before the hashes); the rest is hashes.
#pragma once

#include <cstdint>
#include <cstring>

namespace ForjaMano
{
	struct Maquina
	{
		uint64_t (*r)[2]; // the EE's registers, 128 bits
		uint32_t* f; // COP1's, as bits
		uint8_t* ram; // 32 MB
		uint8_t* spr; // 16 KB
		int64_t libres; // the PS2's cycles until its next event; a long loop leaves around there
		uint32_t ciclos = 0; // what it took
	};

	enum Reg : uint32_t { zero, at, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0, s1, s2, s3, s4, s5, s6, s7, t8, t9, k0, k1, gp, sp, fp, ra };

	inline uint32_t U(const Maquina& m, uint32_t r) { return static_cast<uint32_t>(m.r[r][0]); }
	inline void Pon(Maquina& m, uint32_t r, uint32_t v) { m.r[r][0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); } // as a 32-bit operation does

	// Where n bytes from a are, or null: RAM (its three windows) or the scratchpad, whole.
	inline uint8_t* Dir(const Maquina& m, uint32_t a, uint32_t n)
	{
		constexpr uint32_t RAM = 0x2000000;
		if (const uint32_t w = a >> 28; w == 2 || w == 3)
			a &= 0x0fffffff;
		if (a < RAM)
			return n <= RAM - a ? m.ram + a : nullptr;
		if ((a & 0xffffc000u) == 0x70000000u)
			return n <= 0x4000 - (a & 0x3fff) ? m.spr + (a & 0x3fff) : nullptr;
		return nullptr;
	}
	template <class T> inline T Lee(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
	template <class T> inline void Deja(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }

	constexpr int MAX_DIR = 64, MAX_COSTE = 24;
	// What the code of the function says: its addresses (in the order they are in it), and what its pieces cost in the PS2's cycles.
	struct Datos
	{
		uint32_t pc = 0;
		uint32_t dir[MAX_DIR] = {}; // a lui with its addiu, load or store: the whole address. From gp: the offset. A jal out of it: where to
		uint32_t coste[MAX_COSTE] = {};
	};

	struct Firma
	{
		uint64_t h = 0;
		int n = 0;
		uint32_t dir[MAX_DIR];
	};

	// The fingerprint of n words at w (which are at pc in the PS2). Left out: jumps out of the function, what is relative to gp and a lui with
	// what follows it when that is an addiu, a load or a store (a lui with an ori is a number: it stays).
	inline bool Firmar(const uint32_t* w, int n, uint32_t pc, Firma& s)
	{
		constexpr int TOPE = 768;
		if (n > TOPE)
			return false;
		uint8_t quita[TOPE] = {}; // 1: its lower half
		int16_t alto[32];
		std::memset(alto, -1, sizeof alto);
		const auto memoria = [](uint32_t op) { return (op >= 0x20 && op <= 0x2f) || (op >= 0x1a && op <= 0x1b) || op == 0x1e || op == 0x1f || op == 0x31 || op == 0x39 || op == 0x36 || op == 0x3e || op == 0x37 || op == 0x3f || op == 0x2c || op == 0x2d; };
		s.n = 0;
		const auto apunta = [&s](uint32_t v) { if (s.n < MAX_DIR) s.dir[s.n] = v; return s.n++ < MAX_DIR; };
		for (int i = 0; i < n; i++)
		{
			const uint32_t op = w[i] >> 26, rs = (w[i] >> 21) & 31, rt = (w[i] >> 16) & 31, simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w[i])));
			if (op == 15) { alto[rt] = static_cast<int16_t>(i); continue; }
			if (op == 9 || memoria(op))
			{
				if (rs == 28 && !(op == 9 && rt == 28)) { quita[i] = 1; if (!apunta(simm)) return false; }
				else if (alto[rs] >= 0) { quita[i] = quita[alto[rs]] = 1; if (!apunta((w[alto[rs]] << 16) + simm)) return false; }
			}
			else if (op == 3 || op == 2)
			{
				const uint32_t t = (pc & 0xf0000000u) | ((w[i] & 0x03ffffffu) << 2);
				if (t < pc || t >= pc + 4u * n) { quita[i] = 2; if (!apunta(t)) return false; }
				else quita[i] = 3;
			}
			// what the instruction writes no longer holds a lui's value
			if (op == 0 || op == 28) alto[(w[i] >> 11) & 31] = -1;
			else if ((op >= 8 && op <= 14) || (op >= 0x18 && op <= 0x19) || (memoria(op) && op != 0x31 && op != 0x36 && !(op >= 0x28 && op <= 0x2f) && op != 0x1f && op != 0x39 && op != 0x3e && op != 0x3f)) alto[rt] = -1;
		}
		uint64_t h = 0xcbf29ce484222325ull;
		for (int i = 0; i < n; i++)
		{
			const uint32_t v = quita[i] == 1 ? w[i] & 0xffff0000u : quita[i] == 2 ? w[i] & 0xfc000000u : quita[i] == 3 ? (w[i] & 0xfc000000u) | ((((w[i] & 0x03ffffffu) << 2) - (pc & 0x0fffffffu)) >> 2) : w[i];
			h = (h ^ v) * 0x100000001b3ull;
		}
		s.h = h;
		return true;
	}

	// The game's code as each function's "Es" sees it.
	struct Codigo
	{
		const uint8_t* ram;
		uint32_t (*ciclos)(uint32_t palabra); // an instruction's cycles in eighths
		uint32_t (*escala)(uint32_t octavos); // a block's, as the recompiler counts them

		const uint32_t* lee(uint32_t a, int n) const { return (a & 3) == 0 && a < 0x2000000u - 4u * n ? reinterpret_cast<const uint32_t*>(ram + a) : nullptr; }
		// The code at pc is the one of that fingerprint: its addresses to s.
		bool es(uint32_t pc, int n, uint64_t huella, Firma& s) const
		{
			const uint32_t* w = lee(pc, n);
			return w && Firmar(w, n, pc, s) && s.h == huella;
		}
		// What the instructions from "de" to "a" (that one too) of the function at pc cost as one block.
		uint32_t coste(uint32_t pc, int de, int a) const
		{
			const uint32_t* w = lee(pc, a + 1);
			uint32_t t = 0;
			for (int i = de; w && i <= a; i++)
				t += ciclos(w[i]);
			return escala(t);
		}
	};

	struct Funcion
	{
		const char* nombre;
		uint32_t primera, segunda; // its first two words, to look at nothing else in the other blocks
		bool (*es)(const Codigo& c, uint32_t pc, Datos& d);
		// 0: nothing done, the game's code goes on; 1: done, back to ra; else the PC to go on at (in the function itself, its frame on the stack).
		uint32_t (*haz)(Maquina& m, const Datos& d);
		uint32_t familia; // a bit, for [Forja] EEManoCuales
		bool coma = true; // it does sums of COP1 as the recompiler's usual mode does them: not with the exact one or another rounding
	};
} // namespace ForjaMano
