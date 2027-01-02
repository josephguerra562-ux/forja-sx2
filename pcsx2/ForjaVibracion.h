// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (695 in the app; the players, 2026-12-31: "he probado con varios juegos y nada con la vibración"): the DualShock 2's motors.
// PCSX2 works out how strong each one goes and hands it to its input sources, and the PS4 has none (ps4/compat/InputStubs.cpp): until the
// 1.15 no game made the controller vibrate. Here the emulated pad leaves what the game asks for (InputManager::SetPadVibrationIntensity)
// and main.cpp sends it to the PS4's controller (VibrateControllers). Nothing of this goes back into the game: online and in Parejo the
// games stay the same.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace ForjaVibracion
{
	constexpr unsigned Lugares = 8; // Pad::GetPad's order
	constexpr int Niveles = 4; // No, 50 %, 100 %, 150 %
	constexpr int DeFabrica = 2;

	struct Motores
	{
		std::uint8_t grande = 0, chico = 0;
		bool operator==(const Motores& o) const { return grande == o.grande && chico == o.chico; }
		bool operator!=(const Motores& o) const { return !(*this == o); }
		explicit operator bool() const { return grande != 0 || chico != 0; }
	};

	// What the game asks for in each place: how many times it asked (the high 16 bits), the large motor and the small one.
	inline std::atomic<std::uint32_t> g_pedido[Lugares] = {};

	inline std::uint8_t Byte(float fuerza)
	{
		return fuerza > 0.0f ? static_cast<std::uint8_t>(std::min(fuerza, 1.0f) * 255.0f + 0.5f) : 0; // a NaN is a 0 too
	}

	// Only the thread that runs the PS2's controllers calls it, at each of the game's reads.
	inline void Pide(unsigned lugar, float grande, float chico)
	{
		if (lugar >= Lugares)
			return;
		const std::uint32_t veces = (g_pedido[lugar].load(std::memory_order_relaxed) >> 16) + 1;
		g_pedido[lugar].store((veces << 16) | (static_cast<std::uint32_t>(Byte(grande)) << 8) | Byte(chico), std::memory_order_relaxed);
	}

	inline int Porciento(int nivel)
	{
		return std::clamp(nivel, 0, Niveles - 1) * 50;
	}

	inline Motores Fuerza(std::uint32_t pedido, int nivel)
	{
		const auto motor = [nivel](std::uint32_t v) { return static_cast<std::uint8_t>(std::min<std::uint32_t>(255, (v & 0xff) * Porciento(nivel) / 100)); };
		return {motor(pedido >> 8), motor(pedido)};
	}

	// One of the PS4's controllers.
	struct Mando
	{
		std::uint32_t pedido = 0;
		double visto = -10.0, mandado = -10.0;
		Motores puesto;

		// True: `motores` has to be sent now. It stops when the player pauses or opens the menu, and a second after the game's last read of the
		// controller (a game that loads or hangs with the motors on). While it lasts it is said again each second.
		bool Toca(std::uint32_t nuevo, int nivel, bool jugando, double ahora, Motores& motores)
		{
			if (nuevo != pedido)
			{
				pedido = nuevo;
				visto = ahora;
			}
			motores = jugando && ahora - visto < 1.0 ? Fuerza(pedido, nivel) : Motores{};
			if (motores == puesto && (!motores || ahora - mandado < 1.0))
				return false;
			puesto = motores;
			mandado = ahora;
			return true;
		}
	};
} // namespace ForjaVibracion
