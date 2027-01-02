// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 630 in the app: what the PS4's keyboard (libSceImeDialog; main.cpp, ForjaKeyboard) is asked for, and its 16-bit texts. Nothing of the
// PS4 here: tools/logros/ tries it in the PC.
//
// A player, 2026-12-31: RetroAchievements "takes my user but not my password". The keyboard of the password asked for its dots (option 4) on the
// default type, and as far as is known that option is only for the basic Latin one or for numbers: the PS4 would refuse it, and the second keyboard
// never opens. The user's has no such option. It's a deduction: no console's log has it yet ("Keyboard: refused" and "Keyboard: open" say it now).
// Every way of asking goes in a list, the likeliest first; a console that takes none with dots gets a keyboard that shows what is written, and its
// title says so.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace ForjaTeclado
{
	enum Clase
	{
		Texto = 0, // a report's comment, a room's code
		Usuario = 1, // a name: no capital by itself, no word learnt
		Clave = 2, // a password, with dots
		ClaveVisible = 3, // a password that shows what is written: the player's choice, or the last resort
	};
	inline bool EsClave(int clase) { return clase == Clave || clase == ClaveVisible; }

	enum : uint32_t
	{
		kSinMayusculas = 0x2,
		kPuntos = 0x4,
		kSinAprender = 0x20,
	};
	enum : int32_t
	{
		kTipoNormal = 0,
		kTipoLatino = 1,
	};
	struct Intento
	{
		int32_t tipo;
		uint32_t opcion;
	};

	// The ways to ask for each keyboard, until one opens. `cuantos`: how many there are.
	inline const Intento* Intentos(int clase, int& cuantos)
	{
		static constexpr Intento texto[] = {{kTipoNormal, 0}};
		static constexpr Intento usuario[] = {{kTipoNormal, kSinMayusculas | kSinAprender}, {kTipoNormal, 0}};
		static constexpr Intento clave[] = {
			{kTipoLatino, kSinMayusculas | kPuntos | kSinAprender}, {kTipoLatino, kPuntos}, {kTipoNormal, kSinMayusculas | kPuntos | kSinAprender}};
		static constexpr Intento visible[] = {{kTipoLatino, kSinMayusculas | kSinAprender}, {kTipoNormal, kSinMayusculas | kSinAprender}, {kTipoNormal, 0}};
		switch (clase)
		{
			case Usuario: cuantos = 2; return usuario;
			case Clave: cuantos = 3; return clave;
			case ClaveVisible: cuantos = 3; return visible;
			default: cuantos = 1; return texto;
		}
	}

	inline void ToUtf16(const std::string& in, char16_t* out, size_t capacity)
	{
		size_t n = 0;
		for (size_t i = 0; i < in.size() && n + 2 < capacity;)
		{
			const unsigned char c = static_cast<unsigned char>(in[i]);
			uint32_t code = c;
			int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
			if (extra)
				code = c & (0x3F >> extra);
			i++;
			for (; extra > 0 && i < in.size(); extra--, i++)
				code = (code << 6) | (static_cast<unsigned char>(in[i]) & 0x3F);
			if (code >= 0x10000)
			{
				code -= 0x10000;
				out[n++] = static_cast<char16_t>(0xD800 + (code >> 10));
				out[n++] = static_cast<char16_t>(0xDC00 + (code & 0x3FF));
			}
			else
				out[n++] = static_cast<char16_t>(code);
		}
		out[n] = 0;
	}

	inline std::string ToUtf8(const char16_t* in)
	{
		std::string out;
		for (size_t i = 0; in[i] != 0; i++)
		{
			uint32_t code = in[i];
			if (code >= 0xD800 && code < 0xDC00 && in[i + 1] >= 0xDC00 && in[i + 1] < 0xE000)
				code = 0x10000 + ((code - 0xD800) << 10) + (in[++i] - 0xDC00);
			if (code < 0x80)
				out += static_cast<char>(code);
			else if (code < 0x800)
			{
				out += static_cast<char>(0xC0 | (code >> 6));
				out += static_cast<char>(0x80 | (code & 0x3F));
			}
			else if (code < 0x10000)
			{
				out += static_cast<char>(0xE0 | (code >> 12));
				out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (code & 0x3F));
			}
			else
			{
				out += static_cast<char>(0xF0 | (code >> 18));
				out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
				out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (code & 0x3F));
			}
		}
		return out;
	}
} // namespace ForjaTeclado
