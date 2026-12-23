// SPDX-License-Identifier: GPL-3.0+
// 437 in the app, "Funciones a mano" ([Forja] EEFuncionesMano). Some games spend a good part of the EE in a few small functions called over
// and over: Bully's heavy place asks 130,000 times a second for the key of a name (copy the text, make it upper case, take its hash), which
// is 6 % of its translated code's time. The recompiler knows such a function by the fingerprint of all its code, with the addresses it uses
// left out, never by where it is or by the game's name; what it does is written here. Anything unusual (a text that doesn't end within its
// page, memory that isn't plain RAM) is left to the game's own code, which is translated behind it as always.
// Header only, without the emulator's types: tools/funciones/prueba.cpp runs the game's code and this side by side.
#pragma once

#include <cstdint>
#include <initializer_list>

namespace ForjaFunciones
{
	inline uint64_t Huella(const uint32_t* w, int n, uint64_t h = 0xcbf29ce484222325ull)
	{
		for (int i = 0; i < n; i++)
			h = (h ^ w[i]) * 0x100000001b3ull;
		return h;
	}

	// The key of a name: where its buffer and its table of kinds of letters are.
	struct Clave
	{
		uint32_t destino = 0;
		uint32_t tabla = 0;
		uint32_t raw_fijo = 0, raw_letra = 0; // the PS2's cycles (in eighths) the game's code takes: in all, and for each letter
	};

	inline constexpr int CLAVE_N = 14;

	// lee(address, count): the code there (count words), or null. cuesta(word): that instruction's cycles in eighths.
	template <class Lee, class Cuesta>
	bool EsClave(uint32_t pc, Lee&& lee, Cuesta&& cuesta, Clave& c)
	{
		const uint32_t* w = lee(pc, CLAVE_N);
		if (!w)
			return false;
		uint32_t m[CLAVE_N];
		for (int i = 0; i < CLAVE_N; i++)
			m[i] = (i == 2 || i == 5 || i == 6 || i == 8) ? (w[i] & 0xffff0000u) : (i == 4 || i == 7 || i == 9) ? (w[i] & 0xfc000000u) : w[i];
		if (Huella(m, CLAVE_N) != 0x7893008229477593ull || w[2] != w[6] || w[5] != w[8])
			return false;
		const auto llamada = [&](int i) { return (pc & 0xf0000000u) | ((w[i] & 0x03ffffffu) << 2); };
		const uint32_t* copia = lee(llamada(4), 69);
		const uint32_t* mayus = lee(llamada(7), 26);
		const uint32_t* suma = lee(llamada(9), 13);
		if (!copia || !mayus || !suma || Huella(copia, 69) != 0x546367b63414942cull || Huella(suma, 13) != 0xfe7a978ea35aca85ull)
			return false;
		uint64_t h = Huella(mayus, 6);
		const uint32_t alto = mayus[6] & 0xffff0000u, bajo = mayus[8] & 0xffff0000u;
		h = Huella(&alto, 1, h);
		h = Huella(mayus + 7, 1, h);
		h = Huella(&bajo, 1, h);
		h = Huella(mayus + 9, 17, h);
		if (h != 0xd16ebef9a5268c6aull)
			return false;
		const auto direccion = [](uint32_t a, uint32_t b) {
			return (a << 16) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(b & 0xffff)));
		};
		c.destino = direccion(w[2], w[5]);
		c.tabla = direccion(mayus[6], mayus[8]);
		// The usual way through: a text that isn't aligned with the buffer goes letter by letter, one that is by eights (a tenth of that).
		c.raw_fijo = c.raw_letra = 0;
		for (int i = 0; i < CLAVE_N; i++)
			c.raw_fijo += cuesta(w[i]);
		for (int i : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 24, 25})
			c.raw_fijo += cuesta(mayus[i]);
		for (int i : {0, 1, 7, 8, 9, 10, 11, 12})
			c.raw_fijo += cuesta(suma[i]);
		for (int i = 0; i < 24; i++)
			c.raw_fijo += cuesta(copia[i]);
		for (int i = 10; i < 24; i++)
			c.raw_letra += cuesta(mayus[i]);
		for (int i = 2; i < 10; i++)
			c.raw_letra += cuesta(suma[i]);
		c.raw_letra += 14; // the copy, by eights
		return true;
	}

	struct ClaveSale
	{
		uint32_t n = 0; // letters
		uint32_t clave = 0; // the hash, all 32 bits
		uint32_t antes = 0; // 131 times the hash before the last letter
	};

	// Both texts may be read and written for "tope" bytes; tabla is where a letter's kind is, from -128 to 127. False: it doesn't end there
	// (what was written is what the game's code writes too).
	inline bool HazClave(const uint8_t* de, uint8_t* a, const uint8_t* tabla, uint32_t tope, ClaveSale& s)
	{
		uint32_t h = 0, antes = 0;
		for (uint32_t n = 0; n < tope; n++)
		{
			uint32_t c = de[n];
			if (!c)
			{
				a[n] = 0;
				s.n = n;
				s.clave = h;
				s.antes = antes;
				return true;
			}
			c = (c - ((tabla[static_cast<int8_t>(c)] & 2u) << 4)) & 0xffu;
			a[n] = static_cast<uint8_t>(c);
			antes = h * 131u;
			h = antes + c;
		}
		return false;
	}
} // namespace ForjaFunciones
