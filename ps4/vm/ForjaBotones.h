// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 579 in the app (Joseph, 2026-12-29: "que puedan modificar los controles de cualquier juego ... que X sea círculo"): what each button
// of the console's controller does in the game, per game ([Forja] Botones, L3+R3 > Partida > Botones del mando). Only the logic: no PS4 headers.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace ForjaBotones
{
	// The rows of the list, in its order. Each is a button of the controller and, by the same number, what it is in the PS2 by default.
	enum Boton : std::uint8_t
	{
		Cruz, Circulo, Cuadrado, Triangulo, L1, R1, L2, R2, L3, R3, Opciones, Panel, Arriba, Abajo, Izquierda, Derecha, Cuantos
	};

	using Mapa = std::array<std::uint8_t, Cuantos>; // mapa[button of the controller] = what it does in the game

	constexpr Mapa Normal()
	{
		Mapa m{};
		for (unsigned i = 0; i < Cuantos; i++)
			m[i] = static_cast<std::uint8_t>(i);
		return m;
	}

	inline bool EsNormal(const Mapa& m) { return m == Normal(); }

	// One letter for each ("0123456789abcdef" is the normal one). Anything that isn't the sixteen, each once, is the normal one: no file can
	// leave a game without a button.
	inline Mapa Leer(std::string_view text)
	{
		Mapa m{};
		unsigned seen = 0;
		if (text.size() != Cuantos)
			return Normal();
		for (unsigned i = 0; i < Cuantos; i++)
		{
			const char c = text[i];
			const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
			if (v < 0 || (seen & (1u << v)) != 0)
				return Normal();
			seen |= 1u << v;
			m[i] = static_cast<std::uint8_t>(v);
		}
		return m;
	}

	inline std::string Escribir(const Mapa& m)
	{
		std::string text;
		for (const std::uint8_t v : m)
			text += "0123456789abcdef"[v & 15];
		return text;
	}

	// The button does `hace`, and the button that did it takes this one's: nothing of the game is left without a button, and nothing is in two.
	inline Mapa Elegir(const Mapa& base, unsigned boton, unsigned hace)
	{
		Mapa m = base;
		if (boton < Cuantos && hace < Cuantos)
			std::swap(m[boton], *std::find(m.begin(), m.end(), static_cast<std::uint8_t>(hace)));
		return m;
	}

	// The next thing for the button (or the one before). 589 in the app: always one swap from `base`, the map there was when the player came to
	// this button. From the last step's, going to one that isn't next to it moved all the buttons in between too, and all the way round left
	// the other fifteen moved.
	inline void Cambiar(Mapa& m, const Mapa& base, unsigned boton, int paso)
	{
		if (boton < Cuantos)
			m = Elegir(base, boton, (m[boton] + Cuantos + (paso < 0 ? -1 : 1)) % Cuantos);
	}

	// What is pressed, from the controller's to the game's. bits: one for each Boton, L2 and R2 by their travel (l2, r2: 0-255). A trigger
	// that does a button's work presses it from a quarter of its travel; a button that does a trigger's presses it whole.
	struct Pulsado
	{
		std::uint32_t bits;
		std::uint8_t l2, r2;
	};
	inline Pulsado Aplicar(const Mapa& m, const Pulsado& in)
	{
		Pulsado out{};
		for (unsigned i = 0; i < Cuantos; i++)
		{
			const bool gatillo = i == L2 || i == R2;
			const std::uint8_t recorrido = i == L2 ? in.l2 : i == R2 ? in.r2 : (in.bits & (1u << i)) != 0 ? 255 : 0;
			const unsigned hace = m[i];
			if (hace == L2 || hace == R2)
				(hace == L2 ? out.l2 : out.r2) = recorrido;
			else if (gatillo ? recorrido >= 64 : recorrido != 0)
				out.bits |= 1u << hace;
		}
		return out;
	}
} // namespace ForjaBotones
