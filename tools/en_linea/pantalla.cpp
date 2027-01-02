// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (643 in the app): how long it goes from the controller to the picture inside of one console, with ps4/core/ForjaPantalla.h itself: the
// EE with its limiter (VMManager::Throttle), the GS and the GPU behind it, and the flips in a queue, one at each refresh. The times are made up,
// around what the console's logs say of games that go at full speed; what it tells is how much of the delay is only waiting.
//   g++ -std=c++20 -O2 -I. tools/en_linea/pantalla.cpp -o /tmp/pantalla && /tmp/pantalla
#include "ps4/core/ForjaPantalla.h"

#include <cmath>
#include <cstdio>
#include <deque>
#include <vector>

struct Dado
{
	uint64_t x = 88172645463325252ull;
	double Uno()
	{
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		return static_cast<double>(x >> 11) / 9007199254740992.0;
	}
};
struct Caso
{
	const char* nombre;
	double ee = 11, ee_mas = 3, gs = 3, gs_mas = 2, gpu = 6, gpu_mas = 2; // ms
	double tiron = 0, tiron_ms = 0; // one of so many frames, up to that long
	int cada = 1; // vsyncs that each picture of the game lasts
	double ppm = 0; // the limiter's clock against the TV's
};
struct Resultado
{
	double media = 0, repetidos = 0, largos = 0, cola = 0;
	uint32_t frenado = 0;
};

static Resultado Corre(const Caso& c, bool freno, bool antes, double minutos, uint64_t semilla)
{
	constexpr double T = 1000 / 59.94;
	const double P = T * (1 + c.ppm * 1e-6);
	ForjaPantalla::Empieza(freno);
	ForjaPantalla::Vigia vigia;
	Dado dado;
	dado.x ^= semilla * 0x9E3779B97F4A7C15ull;
	Resultado r;
	const uint32_t n = static_cast<uint32_t>(minutos * 60000 / T);
	double linea = 1000 + dado.Uno() * T, gs_libre = 0, gpu_libre = 0, sale = 0; // the limiter's frame; when each is free; the last picture's refresh
	std::vector<double> sale_todos; // when each picture is shown
	double empieza = linea, suma = 0;
	uint32_t cuentan = 0, malos = 0, largos = 0;
	for (uint32_t f = 0; f < n; f++)
	{
		const double mando = empieza; // the controller goes in at the vsync, and the game sees it in this frame
		double hecho = empieza + c.ee + dado.Uno() * c.ee_mas;
		if (c.tiron > 0 && dado.Uno() < c.tiron)
			hecho += dado.Uno() * c.tiron_ms;
		const double quiere = linea + P; // Throttle
		double sigue = std::max(hecho, quiere);
		linea = hecho - quiere >= P ? quiere + std::floor((hecho - quiere) / P) * P : quiere;
		double pide = antes ? hecho : sigue; // the vsync's packet: when the GS can end the picture
		if (f % static_cast<uint32_t>(c.cada) == 0)
		{
			gs_libre = std::max(gs_libre + 1, pide + c.gs + dado.Uno() * c.gs_mas);
			// Depth(): no more than two pictures behind the one shown
			if (sale_todos.size() >= 3)
				gs_libre = std::max(gs_libre, sale_todos[sale_todos.size() - 3]);
			gpu_libre = std::max(gpu_libre + 1, gs_libre + c.gpu + dado.Uno() * c.gpu_mas);
			const double va = gpu_libre;
			uint32_t delante = 0;
			double mostrado = std::floor(va / T) * T;
			for (size_t i = sale_todos.size(); i-- > 0 && sale_todos[i] > va;)
				delante++;
			vigia.Cambio(ForjaPantalla::Espera(static_cast<uint64_t>(va * 1000), static_cast<uint64_t>(mostrado * 1000), delante, static_cast<uint32_t>(T * 1000)), static_cast<uint32_t>(T * 1000));
			const double antes_sale = sale;
			sale = std::max((std::floor(va / T) + 1) * T, sale + T);
			sale_todos.push_back(sale);
			if (f > n / 10)
			{
				suma += sale - mando;
				cuentan++;
				malos += sale - antes_sale > T * (c.cada + 0.5);
				largos += delante > 0;
			}
			if (gs_libre - sigue > 2 * P) // VsyncQueueSize
				sigue = gs_libre - 2 * P;
		}
		empieza = sigue;
		if (freno)
		{
			const double us = ForjaPantalla::freno.Cuadro() / 1000.0;
			empieza += us, linea += us;
		}
	}
	r.media = suma / cuentan;
	r.repetidos = malos / (minutos * 0.9);
	r.cola = 100.0 * largos / cuentan;
	r.frenado = ForjaPantalla::frenado_ms.load();
	return r;
}

int main()
{
	const std::vector<Caso> casos = {
		{"60 FPS, le sobra tiempo", 8, 2},
		{"60 FPS, normal", 11, 3},
		{"60 FPS, normal, un tiron cada 10 s", 11, 3, 3, 2, 6, 2, 1 / 600.0, 25},
		{"60 FPS, justo, un tiron cada 2 s", 13, 3, 3, 2, 7, 3, 1 / 120.0, 15},
		{"60 FPS, relojes distintos (+40 ppm)", 11, 3, 3, 2, 6, 2, 1 / 600.0, 25, 1, 40},
		{"60 FPS, relojes distintos (-40 ppm)", 11, 3, 3, 2, 6, 2, 1 / 600.0, 25, 1, -40},
		{"30 FPS, normal", 11, 3, 3, 2, 14, 4, 0, 0, 2},
		{"30 FPS, un tiron cada 10 s", 11, 3, 3, 2, 14, 4, 1 / 600.0, 25, 2},
	};
	std::printf("ms del mando a la imagen (media de 40 partidas de 10 minutos); cola: imagenes que esperan detras de otra; repetidas: refrescos sin imagen nueva\n");
	for (const Caso& c : casos)
	{
		std::printf("%-38s", c.nombre);
		for (int modo = 0; modo < 4; modo++)
		{
			Resultado m;
			for (uint64_t s = 1; s <= 40; s++)
			{
				const Resultado r = Corre(c, modo & 1, modo & 2, 10, s);
				m.media += r.media / 40, m.cola += r.cola / 40, m.repetidos += r.repetidos / 40, m.frenado += r.frenado;
			}
			std::printf(" | %s %5.1f ms, cola %3.0f %%, repetidas/min %4.1f", modo == 0 ? "hoy" : modo == 1 ? "frena" : modo == 2 ? "antes" : "las dos", m.media, m.cola, m.repetidos);
		}
		std::printf("\n");
	}
}
